# Porting SDL 2 programs that use OpenGL or OpenGL ES

**Worked port:** SDL 2's own GL test programs (and `loopwave`, for
sound), built from their unchanged source by `build/build-ports.sh` into
`stage/ports/sdl2-tests`:

- `testgl2`: desktop OpenGL;
- `testgles`: OpenGL ES 1.1;
- `testgles2`: OpenGL ES 2.0 shaders.

This is the easiest route to RISC OS. SDL already has a RISC OS video
driver, and riscos-mesa's SDL2 adds OpenGL to it (link `-lEGL` too: it
can show GL windows through EGL), so a program that gets its window and
context from SDL has no window code to change.

## What SDL gives you

- **Contexts:** `SDL_GL_CreateContext` in a desktop window or full screen:
  - desktop OpenGL 2.1 (compatibility);
  - OpenGL ES 1.1 and 2.0: `SDL_GL_CONTEXT_PROFILE_MASK` =
    `SDL_GL_CONTEXT_PROFILE_ES` with major version 1 or 2.
- **Refused:** core profiles and OpenGL 3.x or ES 3.x. Context creation
  fails, as it does on any driver that can't provide them.
- **Swapping and vsync:** `SDL_GL_SwapWindow`. `SDL_GL_SetSwapInterval(1)`
  paces a window without stopping other tasks, and waits for the vsync
  when full screen.
- **Functions:** `SDL_GL_GetProcAddress` finds every GL and GLES function.
  They're also linked directly, so code that calls `glClear` without
  loading it works too.
- **Drawing faster on a Pi:** a smaller render size and the hardware
  overlay, both switched on with hints. See
  [Drawing faster](#drawing-faster-render-size-and-hardware-overlay)
  below.
- **Windows:** resizing, switching to full screen and back, and EX0 EY0
  (180 dpi) scaling are handled by the driver.
  The hint `"SDL_RISCOS_WINDOW_SCALE"` (`SDL_SetHint`, or a system
  variable of that name; `SDL$WindowScale` also works) sets the scale;
  `SDL_ShowWindow` / `SDL_HideWindow` work.
- **Full screen, two kinds:**
  - `SDL_WINDOW_FULLSCREEN_DESKTOP` gives a *full window*: a borderless
    desktop window covering the screen, as RDPClient's full window mode.
    The program keeps multitasking: other programs (a game server in a
    TaskWindow, say) keep running, other windows can open over it, and a
    click on the game brings it back to the front. While the pointer is
    over the game it stops 2 pixels above the screen's bottom, so the
    icon bar's "bring to front automatically" option doesn't pop the icon
    bar over the game; that row counts as the bottom row, so edge
    scrolling still works (`*Set SDL$PointerMargin 0` turns this off).
    The icon bar is still reached with Shift-F12 or by moving the pointer onto
    another window first.
  - `SDL_WINDOW_FULLSCREEN` changes the screen mode and owns the screen:
    the desktop stops until the program goes back to a window. It's the
    faster kind.
  - The hint `"SDL_RISCOS_FULLSCREEN_WINDOW"` (or a system variable of
    that name) = `"1"` makes both a full window (with the mode change,
    for `SDL_WINDOW_FULLSCREEN`); `"0"` makes both the single tasking
    kind, as before.
- **2D drawing (SDL's surfaces and `SDL_BlitSurface`)** uses SDL's ARM
  NEON routines (ARMv6 SIMD ones without NEON) from 20.3.5-10, for
  sprites with alpha, `SDL_FillRect` and some pixel conversions. SDL picks
  them itself. To get them for sprites with alpha, blit onto a surface
  **without** alpha in the window surface's byte order (the window
  surface itself, or one made with `SDL_PIXELFORMAT_XBGR8888`), from
  sprites in the same order with alpha (`SDL_PIXELFORMAT_ABGR8888`, or
  `SDL_ConvertSurface` to the window surface's format with alpha added).
  Onto a surface with its own alpha, SDL uses its C code, as before.
  `sdlblitbench` in the test programs measures it.
- **Quitting:** the close icon sends `SDL_WINDOWEVENT_CLOSE` (and SDL then
  sends `SDL_QUIT` if it was the last window), the icon bar menu's Quit
  sends `SDL_QUIT`. A desktop shutdown or the Task Manager's Quit also
  sends `SDL_QUIT`, so the program can save or confirm first; the
  shutdown carries on once it has quit. A program that keeps running
  after Message_Quit is ended at its next event pump, as RISC OS requires.
- **The icon bar menu:** Info, Help (when the application has a `!Help`)
  and Quit, as in the standard applications. Info opens "About this
  program": the program's name, and `SDL_RISCOS_APP_PURPOSE`,
  `SDL_RISCOS_APP_AUTHOR`, `SDL_RISCOS_APP_PORTED_BY` and
  `SDL_RISCOS_APP_VERSION` where the program has set them with
  `SDL_SetHint`. `SDL_RISCOS_APP_WEBSITE` (the whole address, with its
  `https://`, up to 235 characters) adds a Website row, and a click on it
  opens the address in a web browser. Values are held up to 255 characters; a field is no wider
  than 1200 OS units (or the screen), and a longer value is cut off.
  `SDL_RISCOS_MENU_OPTIONS` (`"Label=Variable;..."`, as a hint or a system
  variable) adds up to four options with a tick, each ticked while its
  system variable is `on`; choosing one sets it to `off` or `on` for the
  program to read. Labels are cut to 11 characters and variable names to
  47. (A hint can also come from a system variable, but `SDL_GetHint`
  doesn't see one set with `*Set` after the program has started.)
- **Starting from a TaskWindow:** a desktop window can't be opened there
  (the TaskWindow already is the program's Wimp task): `SDL_CreateWindow`
  fails with "Can't open a desktop window from a TaskWindow: start the
  program with *WimpTask". Start SDL programs from `!Run`, or type
  `*WimpTask Run prog args`.
- **Mouse clicks** are never lost, even at a few frames a second: a click
  pressed and released between two event pumps is reported as a press and
  a release where it happened.
- **Input focus:** the desktop's input focus (the caret) is SDL's keyboard
  focus, so `SDL_WINDOWEVENT_FOCUS_GAINED` / `FOCUS_LOST` arrive when the
  user clicks on the game or in another program's window, and
  `SDL_GetKeyboardFocus` says which. A window has it when it opens and
  when it's clicked; single tasking full screen always has it. (Before
  20.3.5-18 the events never came: a game waiting for focus, such as
  ClassiCube's pause menu, waited for ever.)
- **Mouse look:** `SDL_WarpMouseInWindow` moves the pointer
  (`OS_Word 21,3`; window coordinates, through the window scale and any
  render size), and `SDL_SetRelativeMouseMode(SDL_TRUE)` works: the
  pointer is hidden and kept in the middle of the window, and
  `SDL_MOUSEMOTION` gives `xrel`/`yrel` in the window's pixels (small
  movements over a stretched picture add up rather than being lost). In
  a desktop window it only holds the pointer while the window has the
  input focus. From 20.3.5-18.
- **Sound:** `SDL_OpenAudioDevice` / `SDL_OpenAudio` play through the RISC
  OS audio driver, over SharedSoundBuffer (it mixes with other programs'
  sound and resamples to the hardware rate). SharedSound is part of RISC
  OS; users install SharedSoundBuffer and StreamManager themselves:
  - **Download:** the `ssb.zip` download on Andrew Sellors' RDPClient
    page, <https://orac.co.uk/software/rdpclient/rdpclient.html>. Merge its `!System` into yours.
  - **Background:** John Duffell's own site (now on the Internet Archive)
    has more details: <https://web.archive.org/web/20110920080106/http://www.duffell.riscos.me.uk/>

  Load the modules in `!Run`:

  ```
  RMEnsure SharedSound 1.07 IfThere System:Modules.SSound Then RMLoad System:Modules.SSound
  RMEnsure StreamManager 0.03 IfThere System:Modules.StreamMan Then RMLoad System:Modules.StreamMan
  RMEnsure SharedSoundBuffer 0.07 IfThere System:Modules.SSBuffer Then RMLoad System:Modules.SSBuffer
  ```

  Without them SDL falls back to its `dsp` driver (DigitalRenderer).
  `SDL_AUDIODRIVER=riscos` or `dsp` forces one. `!LoopWave`
  (SDL's loopwave test) is the worked example.
- **How much sound is queued:** the RISC OS audio driver keeps 150 ms of
  sound queued (never less than three of the program's SDL buffers), so a
  moment when the program's threads don't run (a long plot, a busy desktop)
  doesn't make the sound break up. If yours still does, queue more: set
  `SDL_RISCOS_AUDIO_QUEUE_MS` (20-2000) in `!Run`, for example
  `Set SDL_RISCOS_AUDIO_QUEUE_MS 300`, or as an SDL hint. More means sound
  effects start that much later. The buffer size the program asks SDL for
  (SDL_mixer's chunk size, `samples`) is separate: before 20.3.5-19 a
  bigger buffer was the only way to queue more, so ports that raised it to
  4096 can go back to a smaller one and set the queue instead, for quicker
  sound effects. The driver never sleeps the program's main thread: if the
  sound breaks up only while the game is busy, its main loop may need to
  yield (`SDL_Delay` or `sched_yield`) so SDL's sound thread gets a turn.
- **OpenAL:** programs that use OpenAL (games with 3D sound) link the
  devkit's `libopenal.a` (OpenAL Soft 1.19.1): `-lopenal -lSDL2 -lEGL -lOSMesa
  -lstdc++ -lz -lm`. It plays through SDL's sound, so the modules above
  are needed the same way. OpenAL mixes in SDL's audio thread: link with
  UnixLib 5.0.1 or later and load PThreadTicker (see the README). OpenAL's error
  messages go to stderr, which opens a command window in the desktop; set
  `ALSOFT_LOGFILE` to a file in `!Run` to catch them there. `tests/altest.c`
  is a small complete example. From 20.3.5-18 it mixes with NEON where the
  CPU has it (the same samples as the C mixers; `*Set OpenAL$NoNEON 1`
  keeps the C ones). From 20.3.5-19 OpenAL mixes 2048 samples at a time
  on RISC OS (46 ms at 44.1 kHz; it was OpenAL's own 1024), which with the
  queue above keeps about 150 ms queued: no need for 4096, which delays
  every sound effect by about a quarter of a second.
  `Set OpenAL$PeriodSize <samples>` in `!Run` changes it (OpenAL's
  `period_size`, without an `alsoft.conf`). How much is queued is SDL's
  `SDL_RISCOS_AUDIO_QUEUE_MS`, above.
- **MIDI music:** RISC OS has no General MIDI synthesiser of its own.
  [riscos-midisynth](https://github.com/adyoull/riscos-midisynth) plays
  `.mid` files through a SoundFont; its `midisynth_render` output can be
  mixed into an SDL audio callback. OpenTTD's RISC OS port uses it.

## Drawing faster: render size and hardware overlay

Drawing time depends on the number of pixels, so a game in a big window
or full screen can be slow. riscos-mesa's SDL has two optional fixes:

- **A render size:** the game draws at, say, 640x480, and the picture is
  stretched to fill the window or the screen.
- **A hardware overlay:** on a Raspberry Pi with the VideoOverlay module,
  the display shows the frames itself and does the stretching for free.

Switch them on before creating the window:

```c
SDL_SetHint("SDL_RISCOS_GL_RENDER_SIZE", "640x480");   /* draw at 640x480 */
SDL_SetHint("SDL_RISCOS_GL_OVERLAY", "1");             /* use an overlay if there is one */
window = SDL_CreateWindow("Game", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                          1024, 768, SDL_WINDOW_OPENGL);
```

Users can set the same names as system variables instead, for example in
`!Run`, so it works without changing the program:

```
Set SDL_RISCOS_GL_RENDER_SIZE 640x480
Set SDL_RISCOS_GL_OVERLAY 1
RMEnsure VideoOverlay 0.00 IfThere System:Modules.VideoOverlay Then RMLoad System:Modules.VideoOverlay
```

That's all. The desktop window is 1024x768, but the program sees a
640x480 window everywhere: `SDL_GetWindowSize`, `SDL_GL_GetDrawableSize`,
window events and mouse positions are all in the 640x480 space, full
screen included.

On a Pi 4, sdlgltest's lit cube in a 1024x768 window ran at 78 frames a
second drawing at full size, 134 drawing at 640x480, and 214 drawing at
640x480 through an overlay.

**Things to know:**

- Without either hint, GL windows work exactly as before.
- If there's no overlay (no VideoOverlay module, not enough GPU memory,
  or a machine other than a Pi), the picture is stretched by the normal
  plot (the CPU copying it to the screen) instead. Nothing fails. A render
  size (or window) bigger than 2048x1200 pixels never gets an overlay: on
  a Pi 4 that much ran the GPU short of memory and blanked the screen.
- The overlay sits on top of everything on the screen, so it's hidden
  (and frames plotted) whenever another window or menu overlaps the game.
  Draw anything that should appear over the picture with GL, at the
  render size's own pixels (text drawn at screen size and shrunk into the
  frame becomes unreadable), and keep the
  program's other windows beside the game window.
- Call `SDL_PollEvent` (or `SDL_PumpEvents`) between frames, as most
  games do. With an overlay, the display can take at most one new frame
  per screen refresh. A frame that arrives sooner is kept and shown by
  your next `SDL_PollEvent`, so `SDL_GL_SwapWindow` doesn't hold up the
  desktop. (With `SDL_GL_SetSwapInterval(1)` SDL first waits for the refresh
  letting other programs run meanwhile.)
- These windows have no accumulation buffers.
- `"SDL_RISCOS_GL_OVERLAY"` = `"0"` refuses an overlay even when the user
  has `EGL$Overlay` set to `on`.
- **RISC3D:** where EGL gives contexts to RISC3D (a hardware path; RISC
  OS on Linux first, `EGL_VERSION` mentions RISC3D), SDL's GL windows use
  riscos-mesa's EGL by default, so GL games are drawn by RISC3D after a
  relink, with no code change. Elsewhere the default is unchanged.
  `"SDL_RISCOS_GL_EGL"` = `"0"` keeps the old path (OSMesa drawing into a
  sprite), though OSMesa itself now draws through RISC3D where it can
  (`LIBGL_ALWAYS_SOFTWARE` set keeps it in software); `"1"` uses EGL
  everywhere, which without RISC3D is only useful for testing.
- `"SDL_RISCOS_GL_THREAD"` = `"1"`, set before the GL context is made
  (20.3.5-35): with the MWC module (Multicore) and a GPU, the game's OpenGL
  calls are carried out on another core while its own code goes on. Worth
  it for a game that makes many draws a frame. `"3"` adds a third colour
  buffer. Nothing changes where there's no MWC or no GPU, or with a UnixLib
  before 5.0.3.13. Frames are shown one later (two with `"3"`), and
  `glGet...`, `glGetError`, `glReadPixels` and texture uploads from the
  program's memory (not from a pixel buffer object) wait for the other
  core, so keep them out of the frame where you can. The user's `V3DM$GLThread` (0 or 1) counts
  instead when it's set.
- `"SDL_RISCOS_THREADS_ON_CORES"` = `"1"`, set before the threads are made
  (20.3.5-38): with the MWC module (Multicore), threads the game makes with
  `SDL_CreateThread` run on the other cores, and `SDL_GetCPUCount` says how
  many cores there are, for games that make a thread for each. SDL's own
  threads (sound, timers) stay on core 0. It can be changed between threads,
  to put only some there. The game must be linked with UnixLib 5.0.3.13 or
  later; with an older one, or without MWC, nothing changes. Worth it for
  threads that calculate; one that mostly reads files or waits gains
  nothing, as RISC OS calls are carried out on core 0. Threads there must
  not call the Wimp, and must really be safe beside each other: on one core
  many mistakes never show. The user can try it on a game that doesn't ask
  with `*Set SDL_RISCOS_THREADS_ON_CORES 1` before running it.
- Tried on a Pi 4 so far: the figures above and the mouse. Other windows
  and menus over the game, full screen and screen mode changes have only
  been tested on a PC against a stand-in for the Pi's display.

### The same for software-drawn games (`SDL_GetWindowSurface`)

Games that draw into SDL's window surface (or use SDL's software
renderer) can have both too, with two other hints (or system variables):

```c
SDL_SetHint("SDL_RISCOS_FB_RENDER_SIZE", "800x600");   /* the surface is 800x600 */
SDL_SetHint("SDL_RISCOS_FB_OVERLAY", "1");             /* use an overlay if there is one */
window = SDL_CreateWindow("Game", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                          1600, 1200, 0);
surface = SDL_GetWindowSurface(window);                /* 800x600, ordinary memory */
```

The surface stays in ordinary memory at the render size (32 bits a pixel,
in the screen's colour order); `SDL_UpdateWindowSurface` and
`SDL_UpdateWindowSurfaceRects` copy what changed (the rectangles' bounding
box) to riscos-mesa's EGL, which shows it through an overlay, or else
plots it stretched over the window. As for GL, the program sees the
render size everywhere (window size, events, the mouse), held frames are
shown by the next `SDL_PollEvent`, full screen keeps a multitasking
full screen window, and anything that doesn't work out (no EGL surface)
leaves the ordinary framebuffer. `SDL_RISCOS_FB_OVERLAY` on its own
gives the overlay at the window's size. To find out how the picture is
being shown, ask EGL about the surface SDL keeps as the window's data
`"SDL_RISCOS_FB_EGLSurface"`: `eglQuerySurface(eglGetDisplay(EGL_DEFAULT_DISPLAY),
SDL_GetWindowData(window, "SDL_RISCOS_FB_EGLSurface"), EGL_OVERLAY_RISCOS, &v)`
gives 1 through an overlay, 2 overlay hidden, 0 plotted (NULL data: the
ordinary framebuffer). Without either hint software
windows work exactly as before, and SDL built without GL (OpenTTD's
build) has none of this. So far tested only on a PC against stand-ins
for RISC OS and the Pi's display.

## Step by step

1. **Link riscos-mesa's SDL2 and Mesa:**

   ```sh
   $CC $RO_CFLAGS -I$STAGE/include -I$STAGE/include/SDL2 -static prog.c \
       -o '!Prog/!RunImage,e1f' -L$STAGE/lib -lSDL2 -lEGL -lOSMesa -lstdc++ -lz -lm
   ```

   Add `-lGLU` before `-lOSMesa` if the program uses GLU, and
   `-lSDL2_test` for programs built on SDL's test framework.
2. **Pass the defines the program's configure script would.** SDL's test
   programs compile to "No OpenGL support on this system" unless their
   configure defines `HAVE_OPENGL`, `HAVE_OPENGLES` or `HAVE_OPENGLES2`.
   Pass these by hand (`-DHAVE_OPENGL` etc.). Other programs have their
   own feature macros; look for them in `config.h` or the configure
   output.
3. **Send the log somewhere.** `SDL_Log` writes to stderr, and printing
   from a Wimp task opens a command window.
   `ports/sdl2-tests/riscos_output.c` fixes that without touching the
   program:
   - it's a constructor that runs before `main`;
   - if a variable (named at compile time, e.g.
     `-DOUTPUT_VAR='"TestGL2$Output"'`) is set, stdout and stderr go to
     that file.

   Link it in, and set the variable in `!Run`:

   ```
   Set TestGL2$Dir <Obey$Dir>
   Set TestGL2$Output /|<TestGL2$Dir>/Output
   Run <TestGL2$Dir>.!RunImage
   ```

4. **Name and icon:** the task name, the icon bar sprite and the icon
   bar menu title come from the application directory: `!MyGame` gives
   "MyGame" and the `!MyGame` sprite, or the generic application sprite if
   there's none. For your own icon, supply `!Sprites` and add
   `IconSprites <MyGame$Dir>.!Sprites` to `!Run`. `SDL_HINT_APP_NAME`
   changes the name.
5. **Data files:** open them from the application directory
   (`/<App$Dir>/...`), or use `SDL_GetBasePath()`.

## Things to check in the program

- **Loading GL functions:** programs that use a loader (glad, GLEW,
  epoxy) must load through `SDL_GL_GetProcAddress`. There's no
  `dlopen("libGL.so")` on RISC OS.
- **Multisampling:** `SDL_GL_MULTISAMPLEBUFFERS` / `SAMPLES` are
  ignored: the context is made without antialiasing, and
  `SDL_GL_GetAttribute` (which asks the context) reports 0.
- **GL versions:** a program that insists on a core profile or GL 3.x
  needs a fallback path, or it won't run.
- **Speed:** keep windows moderate.
  - Fixed-function GL and ES 1.1 are quick at 640x480.
  - GLSL and ES 2.0 are several times slower.
  - Full screen at a large mode is a lot of pixels: offer a smaller
    window, or render to a smaller framebuffer and scale up.
  - Textures: see "Speed" in [README.md](README.md). `GL_CLAMP_TO_EDGE`
    instead of `GL_CLAMP`, and `glHint(GL_PERSPECTIVE_CORRECTION_HINT,
    GL_FASTEST)` for mipmapped scenes, keep games on the fast path.
- **Threads:** SDL's sound runs in a thread. Link with UnixLib 5.0.1 or
  later and load the PThreadTicker module (see [README.md](README.md)).
- **SDL's GL renderer:** riscos-mesa's SDL deliberately leaves SDL's
  OpenGL *renderer* out. `SDL_CreateRenderer` programs use SDL's faster
  software renderer, and only programs that call GL themselves use Mesa.

## Going native

SDL is a fine way to write a RISC OS GL program: the driver multitasks,
handles the Wimp and uses riscos-mesa underneath. To use EGL directly
instead, for GL views in a window of your own, sprites or several
surfaces, see `docs/EGL-GUIDE.md`.

## Results

- **Raspberry Pi 4 (20.3.5-5):** SDL's three GL test programs (`!TestGL2`,
  `!TestGLES`, `!TestGLES2` in the ports zip) work in desktop windows.
  Each shows under its own name, with its own icon bar icon.
- **Build:** they cross-build unchanged with the steps above.
- **Host rig:** the SDL host harness (`tests/host-harness`) covers the
  driver's GL context creation for desktop GL, ES 1.1 and ES 2.0.
- **For comparison:** `sdlgltest`, the same pattern, ran at 153 fps in a
  640x480 window on the Pi 4, measured before the 20.3.5-7 speed-ups.
