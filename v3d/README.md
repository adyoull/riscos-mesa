# v3d: the GPU library, libMesaGPU

`libMesaGPU` is the part of riscos-mesa that draws on a GPU on native
RISC OS. Today that means the Raspberry Pi 4's V3D, through the
V3DRender module. It is Mesa 26.1.8 built with its v3d gallium driver
and, from 20.3.5-27, its vc4 and etnaviv drivers too:

| RISC3D's DRM device | Mesa's driver | GPU | Module | State |
|---|---|---|---|---|
| `v3d` | v3d | Pi 4, 400, CM4 (V3D 4.2) | V3DRender | in use since 20.3.5-20 |
| `vc4` | vc4 | Pi 2, 3 (VideoCore IV, V3D 2.1; the library is ARMv7, so not the Pi 1 or Zero) | VC4Render | built in |
| `etnaviv` | etnaviv | i.MX6's Vivante GC2000/GC880 | EtnaRender | in use since 20.3.5-29 (GC2000) |
| `panfrost` | panfrost | RK3399's Arm Mali-T860 (Midgard) and other Malis | PanRender | built in from 20.3.5-30; Mesa starts on an RK3399 from 20.3.5-32, drawing not confirmed yet |

VC4Render has no present, imported memory or sync objects, so vc4's
frames are always drawn into a buffer of the library's own and read back
(CPU-cached with VC4Render 0.04's `DRM_RISCOS_BO_CPU_CACHED`). EtnaRender
has a present (0.06) and imported memory (GEM_USERPTR, 0.15). PanRender
(0.03) has neither, so panfrost's frames are read back, as vc4's. (From 20.3.5-39 through a cached buffer, synced round each map.) `V3DM$Fake vc4`, `etnaviv` or `panfrost` runs
their ARM side with nothing drawn (below). It sits beside Mesa 20.3.5, which stays the software renderer,
with every one of its names hidden but one (`riscos_mesa_gpu`), so the
two Mesas link into one program without clashing. (This is case 3 of
RISC3D's "two Mesas" plan.)

Released in 20.3.5-20. It is in the devkit (`lib/libMesaGPU.a`,
`lib/shared/libMesaGPU.so`) and in !MesaLibs (`lib.libMesaGPU/so/1`).

## How a program gets the GPU

**Programs don't choose between the GPU and software: RISC3D decides.**

1. At start-up !RISC3D (in `!Boot.Resources`) loads RISC3D, which loads
   the machine's GPU driver: V3DRender on a Pi 4, 400 or CM4. V3DRender
   registers with RISC3D as a *DRM device*: it takes Linux's v3d requests
   (`DRM_IOCTL_V3D_*`) through one ioctl SWI rather than a command
   stream.
2. The first time a program makes a context, libOSMesa's RISC3D switch
   (`osmesa/r3d_switch.c`) asks RISC3D for its driver. It uses the GPU
   library when all three of these hold:
   - RISC3D's driver is a DRM device;
   - the program carries the GPU library;
   - the library has a Mesa driver for that device (by DRM driver name:
     "v3d").

   Otherwise it uses RISC3D's command stream (Linux3D on RISC OS on
   Linux) or riscos-mesa's software renderer, as before. `RISC3D$Disable`
   or `LIBGL_ALWAYS_SOFTWARE` keeps everything in software.
3. EGL and OSMesa then draw with the GPU library's contexts, exactly as
   they draw with RISC3D's on RISC OS on Linux.

The program never calls V3DRender itself, only RISC3D and the ioctl SWI
RISC3D names. A program carries the library by linking it once:

| Program | Link |
|---|---|
| static | `... -lOSMesa -Wl,-u,riscos_mesa_gpu -lMesaGPU -lstdc++ -lz -lm` (`-u`: libOSMesa refers to it only weakly) |
| mixed | `... -lOSMesa -lMesaGPU ...` (`libMesaGPU.so.1` in !MesaLibs: docs/porting/mixed.md) |

Programs linked without it, including everything linked before
20.3.5-20, draw in software on a native Pi 4. RISC OS has no `dlopen`,
so the library can't be loaded on demand. Its cost is about 15 MB in a
static program; a mixed program shares !MesaLibs' copy.

## What it does on the GPU

- **APIs:** OpenGL 2.1 (compatibility profile) and OpenGL ES 1.1 to 3.1,
  through EGL (and so SDL 2, freeglut and DispmanX) and through OSMesa.
- **Window surfaces draw straight into their own memory.** That covers
  the window's sprite, screen memory full screen, and each screen bank.
  V3DRender maps the memory into the GPU (`DRM_IOCTL_RISCOS_IMPORT_MEMORY`,
  0.11), so nothing is read back. Screen memory, which the CPU doesn't
  cache, is marked so (`DRM_RISCOS_IMPORT_UNCACHED`, 0.13), and V3DRender
  then does no cache work on it.
- **Other buffers are read back** from a buffer the CPU sees cached
  (`DRM_RISCOS_BO_CPU_CACHED`, 0.11). That covers pbuffers, OSMesa's own
  buffers, and windows whose memory can't be mapped.
- **On the owner's Pi 4:**
  - a 640x480 window at 365 fps;
  - full screen at the display's 60 fps;
  - glbench's scenes in 1.6–2.8 ms a frame against 9.7–13.6 ms in
    software;
  - ClassiCube, TORCS, Warzone 2100 and YSFlight run on it.
- **Use V3DRender 0.15 or later:** 0.11–0.14 spend most of a windowed
  program's frame on cache maintenance. With images over a program's own
  memory, 0.23 or later (it follows pages RISC OS moves); 0.25 keeps freed
  pages for the next new buffer, behind Mesa's own BO cache.

## The parts

| Part | What it is |
|---|---|
| `build/build-v3d.sh` | Fetches Mesa 26.1.8 (the release tarball, sha256-checked), patches it, builds it with meson for RISC OS, and makes `libMesaGPU.a` and the test programs. Needs meson 1.4 or later (`MESON=`; `build/ci.sh` installs one). `RO_PIC=1` makes the position-independent build that `build-shared.sh` turns into `libMesaGPU.so.1`. |
| `patches/mesa-26.1.8-riscos-v3d.patch` | Mesa's changes: RISC OS in meson.build and util (UnixLib has no pthread barriers, open_memstream, mkstemps or sysinfo; driconf doesn't match Linux applications); the v3d driver's mmap, munmap and close of the GPU module's file and of sync files; BOs opened by handle (imported memory); a global GL dispatch and context (GCCSDK's thread-local variables are emulated), each thread's own once a second thread draws; `V3DM$Why`. |
| `libdrm/` | The part of libdrm that Mesa's v3d driver uses, as requests to the GPU module (`src/drm_riscos.c`, per V3DRender's docs/INTERFACE.md). The module is found through RISC3D: `RISC3D_Info` r4 bit 0 = DRM device, r5 its ioctl SWI, r6 its DRM driver name; `RISC3D_Open` r1 = its file. The module's answers are Linux errno numbers, mapped to UnixLib's. `xf86drm.h`, `xf86drmMode.h`, `drm.h`, `drm_mode.h` are libdrm 2.4.124's, unchanged (MIT). `include/drm_riscos.h` has the RISC OS requests (sync files, cached buffers, imported memory, GPU time). |
| `frontend/` | `v3dm.h`: contexts and frames on the GPU, after Mesa's hgl frontend and its removed OSMesa one. It picks Mesa's driver by the DRM driver name, so another GPU's module that registers with RISC3D needs only its Mesa driver added. |
| `gpu/`, `include/riscos_mesa_gpu.h` | The library's one entry point, `riscos_mesa_gpu()`: a table of functions (device, create, destroy, make current, read back, draw into, finish, the gl entry points, sharing, images over memory) that libOSMesa's RISC3D switch uses. `tools/gpu-functions.py` makes the gl entry point list. |
| `tests/v3dtri.c`, `tests/v3dgles2.c` | Bring-up tests on the GPU without EGL: a fixed-function triangle and quad; OpenGL ES 2.0 with GLSL, a vertex buffer, a texture and blending at 1920x1080. The EGL ones are `gpu-egltest`, `gpu-glestest` and `gpu-glbench`, in the tests-mixed zip. |

The library is linked from all of the above with `ld -r`. Every defined
name is prefixed `mgpu_` and made local except `riscos_mesa_gpu`, and
`.group` sections are dropped. Mesa 20.3.5's and 26.1.8's GLSL compilers
share C++ names whose COMDAT groups would otherwise merge.

## Sharing and threads (from 20.3.5-23)

- **Sharing:** a context can share another's objects (textures, buffers,
  renderbuffers, framebuffers, programs): `eglCreateContext` with a
  share context that is the GPU library's gives another of its contexts,
  through `create_shared` (interface version 3) and Mesa's own sharing.
- **Threads:** contexts can be current in different threads at once, each
  thread with its own (a program can paint in one thread and composite
  in another). Mesa 26's glapi keeps the current dispatch and context in
  plain globals, read directly while one thread draws (GCCSDK's
  thread-local variables are emulated, a call per use); it also keeps each
  thread's own, and reads those instead once a second thread makes a
  context current (`_mesa_glapi_riscos_threads`, as Mesa 20's glapi did
  without TLS). The RISC3D switch keeps its current context per thread too.
  Threaded programs load PThreadTicker, as always.
- **Fences:** `EGL_KHR_fence_sync` does a glFinish when the fence is made,
  so it is signalled at once and safe across threads.
- `gpu-share` (tests-mixed, `mx-gpu-share`) checks all of this: two GLES 2
  contexts on the surfaceless platform, the second sharing the first, both
  current in two threads switched pre-emptively, each seeing only its own
  state, sharing a texture and a framebuffer, and a fence. Under QEMU with
  `V3DM$Fake`: 14 checks pass, with the threads interleaved over 20,000
  rounds.

## Drawing into the program's own memory (from 20.3.5-23)

`EGL_RISCOS_image_memory` (in `EGL/eglext_riscos.h`, listed only where
this library draws) makes an EGLImage over memory the program has: a
shared memory buffer another task shows, say. The library maps it into the
GPU, as it maps window surfaces (`DRM_IOCTL_RISCOS_IMPORT_MEMORY`), and
gives Mesa a resource in rows over it through the frontend's
`get_egl_image`. `glEGLImageTargetRenderbufferStorageOES` makes it a
renderbuffer, so a framebuffer object draws straight into the memory with
nothing read back; `glEGLImageTargetTexture2DOES` makes it a texture (V3D
samples a tiled copy, made again when the GPU has drawn into it).

- The memory: 4 KB aligned, whole pages to the end of its last row, rows
  a multiple of 16 bytes, at most 4096 x 4096. It must stay put while the
  image, or a renderbuffer or texture made from it, is left. Every page
  must have a physical page behind it: each is looked up first, and one
  that has none is read once (areas that put pages in when touched do so)
  and then refused if it still has none. Pages RISC OS moves afterwards
  are followed by V3DRender (0.23 or later).
- Byte order by DRM format: ARGB8888 (B,G,R,A, cairo's ARGB32), XRGB8888,
  ABGR8888 (R,G,B,A, a sprite's), XBGR8888.
- The memory's first row is GL's y = 0 (a framebuffer object's bottom
  row): a program wanting the top first draws with y flipped.
- `glFinish`, or a fence (riscos-mesa's finish when made) and
  `eglClientWaitSyncKHR`: then the frame is in the memory, and V3DRender
  has cleaned the processor's caches over it.
- `gpu-image` (tests-mixed, `mx-gpu-image`) checks it and times a
  1024x768 frame drawn into memory against drawn and read back.

## Finding problems

All of these are system variables, read when the program starts:

| Variable | What it does |
|---|---|
| `V3DM$Stats` | Every 5 s on stderr: each kind of request to the GPU module with its count and the ms spent in it; how many buffers came from Mesa's BO cache and how many were made new (CREATE_BO is dear natively, so on RISC OS the cache keeps freed BOs 8 s, up to 128 MB (`V3DM$BOCache`), and gives BOs up to a quarter bigger than asked). Then, with V3DRender 0.13 or later, this program's GPU jobs and their time on the GPU per queue. Shows whether a slow program waits for the GPU or the CPU. |
| `V3DM$Why` | A line per job Mesa submits: why (`pipe flush` for glFlush, glFinish, a swap or a read-back; `reading a resource a job writes`; `writing a resource a job reads`; `a BO a job uses`; `directly` for blits, clears and compute), and two addresses as offsets from `v3d_job_submit`, to look up in the shared build's link map `stage/shared/obj/libMesaGPU.so.1.map` (sections are named after functions). |
| `V3DM$CallTime` | Set when the program starts: the busiest GL functions (draws, uniforms, binds, state, uploads, and those that give a value back such as `glGetError`) are counted, one call in 16 is timed, and every 5 s stderr gets a line per function (calls a frame, µs each, ms a frame) and the totals. For seeing how much of a program's time in GL calls is Mesa's own. Costs a little itself: two clock reads per timed call. |
| `V3DM$GLThread` | Read when a GPU context is made; not set: as the program asks (`EGL_CONTEXT_GL_THREAD_RISCOS`, EGL_RISCOS_gl_thread; SDL's `SDL_RISCOS_GL_THREAD`), which gives a GL thread only on an MWC worker core. On the Pi 4 and the i.MX6. Set, it counts instead of the program: `0` none; `1` runs Mesa's glthread, its thread asking for an MWC worker core (UnixLib 5.0.3.13 with MWC; otherwise core 0); `2` runs it on core 0. A line on stderr says which, and every 5 s three lines say where a frame's time went (the GL thread's batches and GPU requests; the program's thread's waits for it). |
| `V3DM$GLSwap` | With `V3DM$GLThread`: `0` makes a swap wait for the GL thread to finish the frame, as without it (by default a frame the GPU presents whole ends on the GL thread and the swap shows the frame before). |
| `V3DM$GLQueue` | With `V3DM$GLThread`: how many batches of recorded calls (8 KB each) may wait for the GL thread before the program's thread waits, 2 to 254 (254; Mesa's own is 6). |
| `V3DM$GLSpin` | With `V3DM$GLThread` swaps that don't wait: the longest the swap waits for the frame before, and for its present, in user mode (ms), so the GL thread's forwarded requests are served meanwhile; then it sleeps. `0` (the default): sleeps at once, which with MWC 0.19 is as good (it serves them inside V3DRender's waits); 100 for older MWC. |
| `V3DM$GLFrames` | With `V3DM$GLThread` swaps that don't wait: `3` keeps a third colour buffer (a program asks with the attribute's value 3) and shows the frame two behind rather than one, so the present seldom waits for the GPU (a frame more delay); `2` (the default) as before. |
| `V3DM$WorkerPoll` | With `V3DM$GLThread 1`: the microseconds between the GL thread's checks while it waits for the GPU on a worker (100). Each check costs core 0 about 3 µs. |
| `V3DM$PollWaits` | `0`: a GPU wait made by a thread on an MWC worker core is made in the GPU module, on core 0, and holds core 0 until it's over (as to 20.3.5-33). Not set, or `1`: it's waited for on the worker. Threads on core 0 aren't affected. |
| `V3DM$PresentCompute` | `1` (a test): a present at the frame's own size is sent as a 1:1 bilinear scaled present, which V3DRender (0.38 on) copies on the GPU's compute engine instead of the render queue, so it doesn't wait behind the next frame's render. Off by default. |
| `V3DM$BinWait` | `1`: Mesa's own rule, that a draw whose vertex shader samples a texture makes its job's binning wait for the last job. By default (since 28test15) it waits only if one of those textures has been written by the GPU (rendered into, or by the TFU); textures only the CPU fills can't depend on rendering, and the wait stopped every frame's binning running beside the frame before's render. |
| `V3DM$Fences` | Not set: on an MWC worker core, GPU waits are answered from the fences the GPU module publishes (V3DRender 0.59, EtnaRender 0.15 or later), in user mode with no request: fence waits (`glClientWaitSync`, `glFinish`), syncobj waits, buffer busy checks and, on the i.MX6, making uncached buffers ready for the processor. Work that isn't finished is watched from the worker. A request from there takes the thread off its core and waits for core 0. `1`: finished work is answered this way on core 0 too. `0`: never. With V3DRender, not for a program that imports memory in its application slot. |
| `V3DM$FenceSpin` | How long (ms) a wait on an MWC worker looks every 5 µs, giving way to other threads, before it sleeps 0.5 ms or so between looks (2). `0`: ask the GPU module instead. |
| `V3DM$Trace` | Every request to the module, and each frame made, chosen and finished. |
| `V3DM$Dump <file>` | The first jobs (`V3DM$DumpJobs`, default 3) with every buffer they use, for replaying off the Pi; `tools/v3dm-dump.py` prints one. After a GPU hang, V3DRender's `*V3DDump` and its kit's replay are the other half. |
| `V3DM$Fake` | No GPU: the libdrm layer answers as a V3D 4.2 would without running anything (`libdrm/src/drm_riscos_fake.c`), so Mesa's ARM side (start-up, shader compiler, command lists, buffers) runs under RISC OS on Linux in QEMU, or on a Pi beside its own GPU. Nothing is drawn. `V3DM$Fake vc4`: a Pi 3's VideoCore IV as VC4Render answers; `V3DM$Fake etnaviv`: an i.MX6Q's GC2000 as EtnaRender does (20.3.5-27). |
| `V3DM$Overlap 0` | Frames not overlapped (on by default from 20.3.5-26): a window the GPU presents shows each frame as its swap ends, rather than the frame before while the GPU draws this one. To compare. |
| `V3DM$KeepColour` | An overlapped frame's colour buffer is loaded into the tiles when the frame doesn't start with a full clear, as before 20.3.5-26 (to compare). |
| `V3DM$Reserve <MB>`, `V3DM_RESERVE` | The buffer memory the program expects to make, claimed from RISC OS when it opens the GPU (V3DRender 0.49's `DRM_IOCTL_RISCOS_RESERVE`, with NOW), so its first buffers don't wait for pages; 1 to 1024 (from 20.3.5-27). `V3DM_RESERVE` (no `$`) is read first, from the program's own environment: a program can `setenv("V3DM_RESERVE", "64", 0)` before EGL starts, and other programs don't see it; set to `0`, it turns a system-wide `V3DM$Reserve` off for that program. `V3DM$Reserve` is a system variable, so every GPU program started while it's set claims. Nothing happens with an older V3DRender. With `V3DM$Stats` or `V3DM$Trace`, a line on stderr says which was read and what was claimed. |
| `V3DM$BOCache <MB>` | The most Mesa's buffer cache keeps (8 to 512; default 128). |
| `V3DM$TileAlloc <KB>` | The most tile memory a frame's binner gets up front (64 to 65536; default 4096, Mesa's own 512). |
| `V3DM$KeepDepth`, `V3DM$LateFlush`, `V3DM$NoScale` | Depth and stencil stored at the end of a frame; the frame's jobs submitted only when it's shown; our own scaling blit in place of V3DRender's. To compare. |
| `MESA_SHADER_CACHE_DIR`, `MESA_SHADER_CACHE_MAX_SIZE`, `MESA_SHADER_CACHE_DISABLE`, `MESA_SHADER_CACHE_SHOW_STATS` | Mesa's shader disk cache (from 20.3.5-26): by default `<Choices$Write>.MesaLibs.ShaderCache` (`..._DIR` is a RISC OS path), 64 MB, one file an entry, new entries written when the program finishes with the GPU or exits; `true` for `..._DISABLE` turns it off, and `..._SHOW_STATS` gives hits and misses at the end. |
| `V3DM$NoImport`, `V3DM$Uncached`, `V3DM$Tiled` | Turn off the memory import, the cached read-back buffer, or the linear colour buffer, to compare. |

## Not yet

- A program that crashes (rather than exiting) keeps its GPU file (and
  GPU memory) until a restart, unless it is a Wimp task, which RISC3D and
  V3DRender clean up after at its close-down. Programs that exit close it
  themselves (from 20.3.5-23: before, programs that weren't Wimp tasks
  left it).
- Under RISC OS on Linux (RISC3D's command stream) sharing and threads
  come from RISC3D client 0.12 with RISC3D/Linux3D 0.06 and rol-3d 0.20;
  with older parts there, contexts don't share and one thread draws.
- Screen banks don't switch in step with the display on the Pi 4 (as in
  software), so they stay opt-in.
- Only V3D has a Mesa driver here. Another GPU's module (an i.MX6's, say)
  would register with RISC3D the same way and need its Mesa driver added
  to the build and the frontend's table.

## Notes

- Mesa 25.2 or later is needed: 25.0's v3d compiler mis-draws lit,
  textured fixed-function scenes (RISC3D, 15 Nov 2026).
- Nothing shared between Mesa and the libdrm layer may use `off_t`: Mesa
  is built with `_FILE_OFFSET_BITS=64` (UnixLib's `off_t` is then 8 bytes,
  else 4).
- What's left thread-local (call_once, qsort_r's arguments, a strtok-like
  buffer) isn't on the per-call path.
- Threaded programs need PThreadTicker, as with the software renderer.
