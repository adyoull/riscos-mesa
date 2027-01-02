# Changelog

Releases are numbered after the Mesa version they contain; `-N` is the Nth
riscos-mesa build of it. Each release's full notes are on the GitHub
[Releases](../../releases) page.

## 20.3.5-41 (in development)

- **The Raspberry Pi 2 and 3 (VC4Render): textures are read back and copied many times faster (reported by a user).** `glReadPixels` from a framebuffer object took its pixels one by one from memory the processor doesn't cache, and a copy that wasn't of whole 64-pixel tiles (`glCopyTexSubImage2D`, `glBlitFramebuffer`) was made the same way, by the processor. The GPU now copies the tiles to cached memory for the processor to read, and draws those copies itself. On a Pi 3 B, 659x369 pixels of a 1024x773 texture are read in 2.7 ms, from 49, and copied in 2.1, from 68; all of it is read in 7.7, from 159. Needs VC4Render 0.04 or later. `*Set V3DM$Uncached 1` gives the old way, to compare. New test program `gpu-readback`: every pixel, in four formats. Not run on a Pi 2.
- **Drawing while a program exits no longer stops it on a Raspberry Pi 2 or 3.** A function given to `atexit` before OpenGL started, which draws or swaps, ran after the library had closed the GPU, whose memory was gone: an abort on data transfer. The library now closes it last, after all the program's own functions. (`gpu-exitswap` hadn't been run on a Pi 3.)

## 20.3.5-40: 256-colour screens, and the i.MX6's textures

Checked on an ARMX6 and a Pi 4; not run on a Pi 3 (VC4Render), an RK3399 or RISC OS on Linux.

- **Screens of 256 colours or fewer: programs draw there again.** A 32-bit picture plotted with no colour translation table draws nothing in such a mode, and gives no error, so a window stayed empty. SDL's software framebuffer, in a window and full screen, was found and fixed by Rad Restoration (pull request #11); OpenGL windows (EGL) had the same fault and are fixed the same way. The table is made once an update, not once a rectangle: 0.24 ms a frame, from 0.84, in `sdlfbtest` on an ARMX6. In a 180 dpi mode (EX0 EY0) SDL's window is the right size, not a quarter of it. A plot that fails is logged once, and `SDL_UpdateWindowSurface` says so. Checked on an ARMX6 in 256, 16 and 65 thousand colours; 16 million is as it was.
- **The i.MX6: many copies of a shape in one call** (`GL_EXT_instanced_arrays`, and `GL_ARB_instanced_arrays`; asked for by a web browser port). The GC2000 can't do it itself, so the driver makes a draw for each copy: 2.0 microseconds each on an ARMX6, against 5.4 for a program that sets two uniforms and draws, and the program calls OpenGL once. There's no `gl_InstanceID`. New test program `gpu-instancing`.
- **The i.MX6: shaders choose a texture's level in OpenGL ES 2** (`GL_EXT_shader_texture_lod`: `texture2DLodEXT`, `texture2DGradEXT` and the rest). Only where there's no OpenGL ES 3, which has it built in.
- **The i.MX6: `glGenerateMipmap` after drawing into a smaller level** (a fault of 20.3.5-39's). If a program had drawn into level 1 or below through a framebuffer, more than once, the levels made after could show that drawing. `gpu-mipmem` tries it, and now fails if the textures take more memory than they should.
- **The i.MX6: buffers filled again many times in a frame** are given new memory for the first 32 MB only, then the GPU is waited for, as before 20.3.5-39: a job being made holds on to every old one, and could have filled the GPU's 256 MB.
- **After the GPU's memory has been full,** the black texture Mesa keeps is made again for every group of contexts that needs it: one group's could stop another's.
- **Programs with a newer UnixLib get more from the same libraries.** The libraries need nothing that older programs haven't got, but now use `__errno_location` where the program has it (UnixLib 5.0.3.16), so that threads on other cores (MWC) each have their own `errno`. Other newer functions can be used in the same way (`build/unixlib-compat/errno.h`).
- **Build:** the libraries are built with riscos-crossdev 1.14, whichever newer one links the programs (`PROGRAMS_TOOLCHAIN`, `build/env.sh`), so that `.riscos-deps` can go on to new releases. `build/ci.sh` fetches 1.14 when it's needed. The test programs and `gpuprobe` are linked with the newer one.
- Tests: `gpu-instancing` and `gpu-exitswap` fail where they passed without having tried anything; the host tests run SDL's framebuffer on a 256-colour screen.

## 20.3.5-39: the i.MX6's shadows and texture memory

Mostly for the i.MX6. Checked on an ARMX6 (with Flycast, 0 A.D. and the WebGL Aquarium) and a Pi 4; not run on a Pi 3 (VC4Render), an RK3399, whose change is new and untried there, or RISC OS on Linux.

- **The i.MX6: textures with mipmaps take their own size, not three times it (found by a web browser port).** The GC2000 can't draw into a texture as its texture unit reads it, so Mesa gave a texture a second whole copy when its levels were made or its first level copied into place, a third to read the second, and kept them as long as the texture. Eight 1024x1024 textures whose levels were made by `glGenerateMipmap` (43 MB) took 147 MB, and a page or game with many ran out of the GPU module's 256 MB and drew without them. Levels are now drawn in a small scratch texture and copied into place, and whole levels are copied without drawing. Buffers of 1 MB or more are no longer rounded up to the next size (a 5.3 MB texture took 6), and memory kept for reuse goes back a second or two after it was last wanted. On an ARMX6 the same textures take 43 MB, and are made in 43 ms each, from 65 (53 from 81 where the program gives every level). The WebGL Aquarium, which ran out and had no textures, is drawn whole in 185 MB; its speed is the same. Nothing changes on other GPUs. New test program `gpu-mipmem`: the memory, and every level's picture (741 checks).
- **The i.MX6: shadows right in every draw.** With a shadow map (a depth texture with a comparison), only the first draw after the texture was chosen compared: the next ones with the same texture used a shader that didn't, and drew the wrong shadow. Seen in 20.3.5-38; fixed in Mesa 26.3 too.
- **The i.MX6: less work for the processor in each draw,** from Mesa 26.3 (Christian Gmeiner's work on etnaviv): shaders are looked up, and index buffers, uniforms and textures looked at, only when they've changed. A draw takes 0.6 to 1.3 microseconds less (of 2.5 to 14). And a buffer filled again while the GPU still uses it (`glBufferData`, or a whole `glBufferSubData`) is given new memory instead of the GPU being waited for: 21 microseconds, from 95, in a test that does it before every draw. Programs held up by the GPU itself, or by their own work, aren't faster: Flycast and 0 A.D. are as they were. New test program `gpu-drawcost`.
- **A swap while a program exits no longer hangs it.** With Mesa's GL thread in use, a swap made after the program called `exit` (by a function given to `atexit` before OpenGL started) waited for ever for a thread that had stopped. New test program `gpu-exitswap`.
- **After the GPU's memory has been full:** the black texture Mesa keeps for a shader that reads a texture with no picture could be made without memory, and then nothing that used it was drawn for as long as the program ran. It's made again once there is room (v3d, on the Pi 4, and the i.MX6). `gpu-oomtest` tries it.
- **RK3399 (PanRender): frames are read back through the processor's cache.** Without a present, each frame is copied from the GPU's buffer by the processor, and that buffer wasn't cached. Mesa makes it cached now (`PANFROST_BO_WB_MMAP`, PanRender 0.04 or later) and has it synced around every read and write, `glReadPixels` too. `*Set V3DM$Uncached 1` gives the old way, to compare. Not yet run on an RK3399, so how much it saves isn't known.
- `V3DM$Fake panfrost`: the GPU library's stand-in for a GPU can be an RK3399's, and keeps the program's and the GPU's copies of a cached buffer apart until they're synced. New test program `gpu-pancache` uses it: its checks all fail if the cache line size Mesa gives for 32-bit ARM (0, which made every sync empty; 64 now) is put back.

## 20.3.5-38: Mesa 26.1.8 for the GPUs, and SDL threads on other cores

Checked on a Pi 4 and an ARMX6, with 0 A.D. (Pi 4), Flycast and Boxedwine; not run on a Pi 3 (VC4Render), an RK3399 or RISC OS on Linux. Speeds are as before: eight 0 A.D. fights on a Pi 4, alternating with 20.3.5-37's GPU library, all ran at 25 to 26 frames a second. In earlier runs two fights of seven went at 20 frames a second, not 28; why isn't known.

- **The GPU library is Mesa 26.1.8, from 26.1.6** (two bug fix releases, no new features). For the i.MX6: the fix for draws split between two jobs, already in 20.3.5-37, is now Mesa's own (with the order of two steps kept as ours: with Mesa's, pictures drawn into the program's memory weren't finished in a new job), and stale or unused fences are dropped. For the Pi 4: point sprites' texture coordinates, a wrong size read for uniform buffers, and a limit on how fast command buffers grow. For the Pi 3: state left behind by clears and YUV copies. For the RK3399: shader images left bound. And fixes in the shader compiler, and in the GL thread, whose shortcut for sparse draws from the program's own memory was only taken where it shouldn't be. Release notes: https://docs.mesa3d.org/relnotes/26.1.7.html and 26.1.8.html.
- **SDL: a game's threads on other cores.** With the MWC module (Multicore) and the hint `SDL_RISCOS_THREADS_ON_CORES` set to `1`, threads made with `SDL_CreateThread` run on the other cores, `SDL_GetCPUCount` says how many there are (it is 1 otherwise, as before), and SDL's own threads (sound, timers) stay on core 0. While the game waits in `SDL_Delay` or `SDL_WaitEvent` in a window, a call from another core that core 0 must carry out wakes it at once. Off by default; needs UnixLib 5.0.3.13 or later in the game. New test program `sdlthreads`: on a Pi 4 the same work by three threads took 101 ms, from 242.

## 20.3.5-37: a GPU hang on the i.MX6

One fix. Nothing changes on the Pi 4. Checked on a Pi 4 and an ARMX6; not run on a Pi 3 (VC4Render) or an RK3399, whose drivers it doesn't touch.

- **A GPU hang on the i.MX6 (found by Flycast; the hung job read by EtnaRender):** a draw that filled the command stream was finished in a new job with only the state that draw had changed, and the rest (framebuffer, viewport, vertex buffers) was whatever the GPU had left from the job before. One game hung the GC2000 for a second five times in 30 seconds. The room for a whole draw is reserved before its state is reset now, as in Mesa 26.1.7, so a new job always starts with all of it. The buffers such a draw writes, and a running query's, are remembered as waiting for the GPU too.

## 20.3.5-36: Direct3D in Wine and 16-bit colour on the i.MX6, sync files on the RK3399

Fixes only. Nothing changes in the Pi 4's drawing or speed. Checked on a Pi 4 and an ARMX6; not run on an RK3399 or a Pi 3 (VC4Render).

- **Wine's Direct3D on the i.MX6 (found by Boxedwine):** asked with `glGetInternalformativ` whether it can draw into an sRGB format, OpenGL said no on the GC2000, though a framebuffer takes such a texture as a linear one there. Wine keeps its 32-bit colours in those formats, so it made no Direct3D device. The answer is now what a framebuffer does. `GL_FRAMEBUFFER_BLEND` was answered no for every format on the i.MX6; that's right now too.
- **RK3399 (panfrost; found by PanRender's MesaPanTest-7):** Mesa closed the GPU module's sync files with `close`, which closed the program's own files of the same numbers (its output first) and never gave the sync files back, so after 256 frames there were none and frames weren't waited for. They're closed as sync files now, on the i.MX6 and the Pi 3 too, whose drivers had the same fault; the Pi 4's didn't.
- **16-bit colour on the i.MX6:** in a framebuffer with a 16-bit texture (RGB565, RGB5_A1, RGBA4), every other 8x4 block of what was drawn after a clear came out as the clear colour. The GC2000's fast clear isn't used for 16-bit colour any more.
- **The i.MX6's GPU memory full:** a buffer the GPU module refused (its area is 256 MB to begin with) crashed the program or spoiled its picture: seen in a test that draws millions of vertices a frame from the program's memory. As on the Pi 4 since 20.3.5-24: buffers the program has finished with are given back and it is asked again, waiting for the GPU where it still uses them; and if there's still no room, what needs the buffer isn't drawn and `glGetError` says `GL_OUT_OF_MEMORY`. `*Set V3DM$Refuse <n>` (a test) works there too.
- RISC3D client library 0.18: all of a program's RISC3D contexts are closed at its exit (it was the first 16), and the first frame after a window changes size is the new one. For RISC OS on Linux.
- New test programs: `gpu-fbocheck`, what can be drawn into, and whether the picture is right (64 checks); and `gpu-oomtest`, `oomtest` for `!MesaLibs`.

## 20.3.5-35: a crash with two threads on the GPU, and OpenGL on other cores

A program that uses the GPU from two threads could crash or draw wrongly on the Pi 4, in every release with the GPU library, because a lock never worked. It is fixed. With the Multicore (MWC) module, a program can also have its OpenGL work done on another core, on the Pi 4 and the i.MX6, and threads of its own on other cores can draw without holding up core 0. Without MWC nothing else changes in drawing or speed. Checked on a Pi 4 and an ARMX6; 0 A.D. ran two fights of 13 minutes on the Pi 4 and three of 4 minutes on the ARMX6 with a test build of the same library code.

20.3.5-34 was an internal build and wasn't published; everything in it is here.

- **The lock of the cache of GPU buffers never worked (found by 0 A.D., which crashed after ten minutes with Mesa's GL thread on).** Mesa doesn't make that lock ready. On Linux it works all the same, but UnixLib refuses to lock such a mutex (`EINVAL`), so there was no lock at all, and two threads could take the same buffer. It is made ready now, on the Pi 4 (v3d) and the Pi 3 (vc4), and so is a similar lock on the RK3399 (panfrost). The i.MX6's driver has a lock of another kind, which did work. A test in which two threads take buffers of one size all the time crashed at once on the Pi 4 without the fix, and passes with it.
- **OpenGL from a thread on a Multicore (MWC) worker core no longer holds up core 0.** A GPU wait made there went to core 0, which then waited for the GPU itself. Now a finished one is answered on the worker from the fences the GPU module publishes, and one not finished is watched from the worker. Programs set nothing: it is only for threads on worker cores, with the MWC module (interface level 15 or later) and V3DRender 0.59 or EtnaRender 0.15 or later; everything else is as before. It works on the i.MX6 too, whose processor has no timer programs can read (MWC's is used), and there an uncached buffer is made ready for the processor with no request.
  - Pi 4, a worker drawing 640x480 frames of 200 draws while the desktop runs: requests to the GPU module down from 15,267 to 1,698 for 800 frames; a frame takes 1.56 ms, from 2.09, and core 0 keeps all of its time, from 56%. In a window: 2.1 ms a frame, from 3.1, and 93% of core 0, from 59%.
  - ARMX6, the same: requests to the GPU module down from 6,439 to 1,662 for 800 frames; a frame takes 6.1 ms, from 7.1, and core 0 keeps 92% of its time, from 56%. In a window: 12.9 ms a frame, from 15.2, and 87% of core 0, from 41%.
  - `*Set V3DM$PollWaits 0` and `*Set V3DM$Fences 0` give the old way. `V3DM$Stats` counts the requests made from workers.
  - New test program `gpu-workergl`, and a host test of the waits (`tests/host-harness/drm`).
- **Mesa's GL thread on the i.MX6, and programs can ask for it (asked for by 0 A.D.):** with the MWC module, a program's OpenGL calls are only recorded, and a thread of Mesa's on a worker core carries them out while the program goes on.
  - It was a test setting for the Pi 4 (`V3DM$GLThread`). Now a program asks with `EGL_CONTEXT_GL_THREAD_RISCOS` in `eglCreateContext`'s attributes (new extension `EGL_RISCOS_gl_thread`: `EGL_TRUE`, or 3 for a third colour buffer), or with SDL's hint `SDL_RISCOS_GL_THREAD`. Where there's no MWC, no GPU, or a UnixLib before 5.0.3.13, nothing changes; `eglQueryContext` says whether there is one. `V3DM$GLThread`, when set, is the user's choice and counts instead.
  - On the i.MX6, Mesa's etnaviv driver took its record of each mapped buffer from a pool that is one thread's; the GL thread's upload buffers are mapped on the program's, so those records now come from the heap. Swaps there needn't wait for the GL thread either.
  - Pi 4, `gpu-glthread`, 4000 draws a frame beside 15 ms of the program's own work: OpenGL calls take 2.5 ms of the program's thread, from 18.8, and it draws 39.7 frames a second, from 28.8.
  - ARMX6, 1500 draws a frame beside 5 ms of the program's own work: OpenGL calls take 3.8 ms of the program's thread, from 22.5, and it draws 27.8 frames a second, from 23.5. Where the GPU is the limit the frame rate stays, and the time is free for the program.
  - A swap less than a second after the last shows the frame before it (without the thread, 0.1 s), so programs with slow frames gain too: 4000 draws beside 130 ms of work, 6.2 frames a second from 4.8 on the ARMX6, 7.4 from 6.3 on the Pi 4.
  - Texture uploads from the program's memory (`glTexSubImage2D`, not from a pixel buffer object) and calls that give a value back wait for the thread, as in Mesa everywhere.
  - The GPU library's interface is version 18 (`gl_thread`, `has_gl_thread`). New test program `gpu-glthread`.
- **SDL: a Website row in the icon bar menu's Info window (GitHub pull request #9, from David Sharp):** a program that sets `SDL_RISCOS_APP_WEBSITE` to its address gets it as the last row. A click opens it in a web browser: through the URI module if it's loaded, else by asking a running browser, else by starting one the Filer has seen, else an error box gives the address.
- **Build:** `MWC_TOOLCHAIN` links the three Multicore test programs with a newer UnixLib than the libraries are built with (`build/build-shared.sh`).

## 20.3.5-33: windows that went black, software drawing in two threads, and fixes from a full review

A full review of the code found that a window the GPU shows could go black when it was redrawn, in programs with several windows or that let go of their context, and that drawing in software from two threads at once gave wrong pictures. Both are fixed, with a number of smaller faults. Checked on a Pi 4 and an ARMX6: the redraw test that fails five of its nine checks on 20.3.5-32 passes on both, and drawing speed is as in 20.3.5-32.

It takes the place of 20.3.5-32, which was withdrawn soon after it was published because of the black windows; everything listed under 20.3.5-32 below is in this release.

- **From a full review of the code (22 Dec 2026; 33test1):**
  - **A window the GPU shows went black on a redraw** when the program had gone on to another window's context, or had released its context (`eglMakeCurrent` with `EGL_NO_CONTEXT`, `SDL_GL_MakeCurrent` with NULL), until its next frame. The frame is now shown from the context it was drawn in, and is kept when that context moves on to another window or is destroyed. Letting go of a context every frame costs no more than before.
  - **`eglRedrawWindowRISCOS` from a thread the context isn't current in** kept giving a black window. From its first such redraw, each swap keeps a copy of the frame for it, as `eglPlotSurfaceRISCOS` has done since 20.3.5-30.
  - **Drawing in software in two threads at once gave wrong pictures** (since 20.3.5-15): the state of the depth test done before texturing was one for the program. It is each context's now. The shader JIT, which had no lock, is safe between threads too.
  - **Two threads waiting for one EGL sync:** the first to finish destroyed the GPU's fence while the other was still using it. `eglTerminate` left the fences of syncs behind.
  - **Many subwindows** (a 4x4 grid, say) left parts of the window between them undrawn.
  - **A swap with several damage rectangles** is one GPU present, not one each. A damage rectangle with a huge size is clipped, not skipped.
  - **The choice of GPU or software** is made once even when two threads start together.
  - An EGLImage of a sprite loaded into a GPU context leaves the program's `GL_UNPACK_ALIGNMENT` as it was.
  - **SDL:** `SDL_WaitEvent` sees a key let go, and Shift, Ctrl or Alt, with the pointer outside the window. A window surface whose sprite can't be made is no longer freed twice. OpenGL isn't left drawing into a closed window's memory.
  - **GLUT:** a full screen window covers the new screen after a screen mode change, and other windows can grow as big as it.
  - **Build:** `build-v3d.sh` starts afresh when its patch, the toolchain or the compiler flags change; a file dropped from the patch could keep its old object.
  - **Tests:** a new test, `gpu-redraw`, checks from the screen that windows keep their picture, and times letting go of the context every frame (Pi 4: 0.24 ms a frame against 0.23 kept). A swap with three damage rectangles takes 12 ms on the Pi 4, from 22. `gpu-yuvpresent` and it wait for each present whatever `EGL$PresentLate` says.

## 20.3.5-32 (withdrawn): video and program memory on the i.MX6, more of RISC3D 0.17, and fixes from a review

On the i.MX6 (ARMX6), programs that draw into their own memory (browsers) and programs that show video do much less work: only the parts that changed are copied, and a hardware video decoder's pictures are converted and shown by the GPU. On the RK3399, two faults that stopped every program from drawing are fixed, but that isn't confirmed on one yet. Drawing speed on the Pi 4 isn't changed on purpose. RISC3D's stats panel counts frames above 100 a second.

- **RK3399 (panfrost): every program that drew crashed at its first texture or buffer (found by PanRender's MesaPanTest-5; 32test16):** panfrost labels each buffer with a string made by `vasprintf`, and UnixLib's `vasprintf` measures a `long long` argument as an `int`, so the string after it was read from address &08000000. The GPU library now has its own `vasprintf` and `asprintf`, inside it as its other C library names are. Not yet run on an RK3399.
- **From a review of everything since 20.3.5-31 (22 Dec 2026; 32test16):**
  - **`eglPresentImageRISCOS`:**
    - it follows the window's size and the screen mode (before, only a swap did, so a program showing nothing but pictures kept the old size);
    - it refuses a work area surface that isn't its window's only EGL surface (`EGL_BAD_MATCH`), as the GL present does;
    - a GL frame swapped after a picture is shown by that swap, not the frame before it;
    - a picture partly refused is reported, even if its last rectangles were shown;
    - a redraw the GPU refuses plots the surface's own frame instead of leaving the window as it was;
    - it works when EtnaRender's 2D setting is turned on after the program's first GPU present. The answer from before was kept.
  - **Late presents (`EGL_PRESENT_LATE_RISCOS`):** the last present is waited for when a swap or a picture has nothing to show (the window covered), and when the surface is destroyed. A failure of the present before is no longer reported as the new one's.
  - **Waits for a present** end after 5 seconds in all. When UnixLib interrupted the wait it was asked again with the full time, so a GPU that had stopped could hold the program for ever.
  - **YUV images' RGB copies are made at the first bind,** not when the image is made. A decoder's pictures shown only by `eglPresentImageRISCOS` need none, which saves 3.5 MB for each 1280x720 image and one conversion.
  - **Asking EGL for its extensions** no longer starts Mesa's driver on GPUs that can't have YUV images (the Pi's).
  - **Images made right for the CPU** are noted as such only once they are, so a second thread waiting for the same image waits too.
  - **`V3DM$Stats`** counts and times `RISC3D_WAIT` (the waits for presents) and `YUV_PRESENT`.
- **EGL, `EGL_RISCOS_image_memory_yuv` (asked for by riscos-ffmpeg's ReelEGL):** an EGLImage over a hardware video decoder's picture (I420, YV12 or NV12, the planes at offsets in one block of memory, with `EGL_EXT_image_dma_buf_import`'s plane attributes and colour hints), for `glEGLImageTargetTexture2DOES` with `GL_TEXTURE_EXTERNAL_OES`. The GPU makes an RGB copy of the picture each time the image is bound, since a decoder writes each new picture into the same buffer. On the i.MX6 the copy is made by its 2D core (the GC320) through EtnaRender 0.26's own request, at BT.601 or BT.709, video range only, while EtnaRender's 2D setting is on; the extension is listed only then. With EtnaRender 0.28 the conversion is queued and the bind doesn't wait for it (0.28 orders the GPU's next draw from the copy after it); with 0.26 and 0.27 the bind waits for it (about 6 ms for 720p by EtnaRender's kit 26). Measured on the ARMX6 with 0.26 (32test10): 720p pictures bound, drawn into a 1280x720 image and finished in 25.3 ms, against 40-65 ms for ReelEGL's uploads. Mesa's etnaviv then makes its tiled copy of the RGB for sampling. Other GPUs refuse it for now. **`eglPresentImageRISCOS(dpy, surface, image)`** (through `eglGetProcAddress`) shows a YUV image as a window surface's picture straight onto the screen with no GL draw: RISC3D's YUV present (RISC3D 0.18 with EtnaRender 0.28 on the i.MX6 converts and scales it into the window's visible rectangles with the 2D core, bilinear), timed as a swap, with the window's redraws presenting it again until the surface's next `eglSwapBuffers`. It's for pictures with nothing drawn over them; it gives `EGL_BAD_MATCH` where the GPU can't, so a player draws with GL instead. A new test, `gpu-yuvpresent`, shows a 720p picture in a window this way and with GL, checks the screen's pixels and times both. **`EGL_PRESENT_LATE_RISCOS`** (`eglSurfaceAttrib`, or `*Set EGL$PresentLate 1` for every surface): a window surface's presents (its swaps, and `eglPresentImageRISCOS`) return once queued, and each is waited for at the next present instead, so on the i.MX6 the GPU copies while the program makes its next picture. Off by default: a window or menu opened over the picture in those few milliseconds can have that picture copied over it, and a YUV image's memory may be read until the next present returns. The GPU library's interface is now version 17 (`yuv_formats`, `image_create_yuv`, `present_yuv`, `present_late`). The EGL host harness checks the attributes, the present and the late setting (732 checks), and `gpuimage` draws I420 pictures through `samplerExternalOES` and checks the colours, a new picture after a second bind, BT.709, and the time for 720p pictures.
- **RK3399 (panfrost): Mesa's panfrost refused the GPU (found by PanRender's MesaPanTest-4):** panfrost reads its driconf options as its screen is made, and the GPU library gave it none, so its core masks read as 0 and it gave up silently after opening the device. It now gets its own options at their defaults (all cores), as Mesa's pipe-loader gives them. The other drivers read none at screen creation and are unchanged. Not yet run on an RK3399.
- **RISC3D's stats panel showed 100 fps at most (GitHub pull request #8, from David Sharp):** the panel counted a frame only when the clock had moved since the last one. With a clock in centiseconds (OS_ReadMonotonicTime, under the `clock_gettime` libOSMesa links), frames in the same tick were left out, so a program drawing 246 frames a second showed 100, and frames that come in pairs showed 40 fps for 60 or 80. Every frame now counts. A new host test (`tests/host-harness/hud`, in `run-all.sh`) checks steady rates from 25 to 500 fps and paired frames, with a centisecond clock and a nanosecond one.
- **RISC3D's client library 0.14-1** (it was 0.13-5): its stats panel has the same fix, so riscos-mesa's copy (`risc3d/`) matches RISC3D's again. It also brings `lib/r3d_gpu.h`, RISC3D 0.16's present, reserve and import calls (a header only; EGL doesn't use it yet).
- **RISC3D's client library 0.15-1** (test build, 20 Dec; it was 0.14-1): `lib/r3d_gpu.h` gains RISC3D 0.17's calls, `r3d_wait`, `r3d_release` and `r3d_gpu_caps`, the `R3D_PRESENT_CPU_WROTE` and `R3D_PRESENT_FENCE` flags, and the `R3D_E*` error numbers (Linux's, which UnixLib's `<errno.h>` doesn't share for every name). It's a header only, and nothing uses it yet. EGL and libOSMesa's RISC3D switch both build with it included. `r3d_gl.c` is now the same as RISC3D's.
- **libOSMesa's `r3d_present` is now `r3d_gpu_present`:** RISC3D's `r3d_gpu.h` has an `r3d_present` of its own (RISC3D_Present's wrapper), so EGL couldn't include that header. libOSMesa.so.8 still exports the old name as an alias, so an older libEGL.so.1 works with it. Checked by building EGL and libOSMesa's RISC3D switch with `r3d_gpu.h` included.
- **i.MX6 (etnaviv), `EGL_RISCOS_image_memory` at a height that isn't a multiple of 4 (reported by the web browser port, 1536x921):** it was always refused. Mesa's etnaviv resolves whole groups of 4 rows, and only the rows the image named were mapped. The memory mapped is now the height rounded up to 4, which EGL's guide already asked programs to have room for, so the image can give its real height. `gpuimage` gains a compositor's frames (a quad drawn into the same image each frame, finished, and found in the memory) at 1536x921, real and padded height, and 1024x768.
- **EGL, `EGL_SYNC_GPU_FENCE_RISCOS` (asked for by the web browser port):** `eglGetSyncAttribKHR` of a fence made in a GPU context gives the GPU module's own number for it, without waiting: on the i.MX6, EtnaRender's etnaviv fence, which is good from any task. Another task can then show the frame through RISC3D once the GPU has drawn it (RISC3D_Wait, or a present's `IN_FENCE` once the drivers take it), and the drawing task needn't wait. The flush that makes the fence submits the resolve into image memory too. On the Pi 4 it is V3DRender's form of the job, `queue << 29 | job`, from V3DRender's published fences (0.59 or later), which the GPU library now maps whenever V3DRender offers them (waits are still answered from them only with `V3DM$Fences 1`); V3DRender 0.63 takes it as a present's `IN_FENCE`. 0 means nothing to wait for (done, or a GPU that gives no such number). The GPU library's interface is now version 14 (`fence_number`). The EGL host harness checks it (713 checks).
- **i.MX6, images over program memory made right for the CPU only when written:** after `glFinish` or a fence's wait, the GPU library made every `EGL_RISCOS_image_memory` image right for the processor, with a CPU_PREP over all of its memory, though usually one of a browser's 2-4 images had been drawn. Now an image whose memory hasn't been written since (by the GPU's resolve, or marked changed by the program) is skipped. Draw and wait for an image in one thread.
- **RISC3D 0.17's calls, where RISC3D and the driver offer them (V3DRender 0.62, EtnaRender 0.24), with 0.16's way kept for older ones:**
  - **`RISC3D_GPUCaps`:** asked once for the program's context (`V3DM$Trace` prints it). The i.MX6's present takes its copy grid from it (16x4 was hard-coded) and every present its rectangle limit.
  - **`RISC3D_Wait`:** etnaviv's present fences are waited for through RISC3D when the caps say it can (`R3D_PRESENT_FENCE` asked for where the driver takes it), and with etnaviv's own wait otherwise. On the Pi 4 presents keep their sync objects, which V3DRender still offers.
  - **`-ESTALE`:** a present refused because the screen changed is made again at once. The driver has taken note of the new screen, so the second one draws.
  - **Not used, as nothing needs them here:** `CPU_WROTE`, because riscos-mesa presents only buffers the GPU drew or Mesa's write-combined uploads, never memory the processor caches; and `RISC3D_Release`, because GEM_CLOSE still frees imported memory, as the spec allows.
- **EGL, `eglImageDamageRISCOS` for `EGL_RISCOS_image_memory` (asked for by the web browser port):** a program tells EGL which rectangles of an image's memory change in the frames it draws from now on, and the GPU need only write those. On the i.MX6, Mesa's etnaviv draws an image into a tiled copy and the resolve engine copied all of it into the memory at every flush: 1536x921 for a 65x65 spinner, 34-40 ms a frame by the browser's count. With the damage given, only those rectangles are copied (etnaviv's own `EGL_KHR_partial_update` path, rounded out to the resolve engine's grid). Elsewhere it changes nothing: v3d already writes only the tiles drawn into. The GPU library's interface is now version 13 (`image_damage`), so install !MesaLibs whole. The EGL host harness checks the call (711 checks), and `gpuimage` checks that the damage is drawn and times a frame with a 65x65 change, with the damage given and without.
- **The build on a fresh machine (GitHub's CI) failed at the GPU library since 20.3.5-30:** panfrost's build tools (mesa_clc, panfrost_compile) were set up without `-Dinstall-mesa-clc` and `-Dinstall-precomp-compiler`, which a build with no drivers needs to define them at all, and with env.sh's RISC OS compiler and pkg-config. A build machine that already had the tools, set up by hand, didn't notice. Both are fixed in `build-v3d.sh`, which now shows meson's output if that step fails. Checked in a clean Ubuntu 24.04 with only CI's packages, and by a full build that made the tools again.

## 20.3.5-31: dhewm3's black frames on the Pi 4 fixed (GitHub issue #10)

On a Pi 4, the GPU library could draw a frame's last pass without the depth buffer after a swap that wasn't overlapped, so dhewm3 (Doom 3) showed black frames after a pause, or all the time with `V3DM$Overlap 0`. Other GPUs are unchanged.

- **Pi 4: black frames in dhewm3 after a pause, or always with `V3DM$Overlap 0` (GitHub issue #10, reported by David Sharp):** at the end of a frame that isn't overlapped, the GPU library drops the depth buffer's pending store, as it should. v3d's invalidate also marks the buffer, and that mark is taken as "don't load depth" by the first job after the next framebuffer change. Nothing changes the framebuffer at such a swap, so the job that took it was halfway through the next frame: dhewm3's lighting pass, after its depth copy, ran without depth and drew nothing. Now only the store is dropped. The bug dates from 20.3.5-28, but showed only with `V3DM$Overlap 0` until 20.3.5-29 made a swap after a pause non-overlapped. RISC3D's stats panel hid it, because its copy into the frame changes the framebuffer. Checked on the Pi 4 with dhewm3's opening cutscene and `V3DM$Overlap 0`: black before, drawn after.

## 20.3.5-30: Mesa's panfrost driver for the RK3399's Mali GPU (PanRender), fixes from an audit of the GPU library, and two OpenJDK fixes

The GPU library `libMesaGPU` (Mesa 26.1.6) gains Mesa's panfrost driver, so programs can draw on the RK3399's Arm Mali-T860 (Pinebook Pro, RockPro64, Rock Pi 4) through RISC3D and PanRender. It hasn't been run on an RK3399 yet: a test kit has gone out. An audit of the GPU library fixed threading, memory-lifetime and Pi 4 binning problems. For OpenJDK, JOGL programs no longer crash at exit, and a GPU-shown window redrawn from another thread (NASA WorldWind) is no longer black.

- **Mesa's panfrost driver in the GPU library, for PanRender (the RK3399's Arm Mali-T860, Midgard):** `libMesaGPU` now carries Mesa 26.1.6's panfrost as well as v3d, vc4 and etnaviv. When RISC3D names the "panfrost" DRM device, programs draw on the Mali GPU through PanRender (0.03, uAPI panfrost 1.4). Before, they drew in software.
  - **Not yet run on an RK3399:** a test kit for one went out with this release.
  - **Not offered, as PanRender doesn't have them:**
    - the GPU's present: frames are read back and plotted, as with VC4Render;
    - memory the program owns (`EGL_RISCOS_image_memory`): refused, with a reason.
  - **Waits:** `PANFROST_WAIT_BO` waits in slices, as the other waits do.
  - **RISC OS changes in Mesa:** panfrost's mmap/munmap go through the libdrm layer; RISC3D's file is opened and closed by the library, not the driver; the shader cache's identity is the library's.
  - **The build** now needs LLVM, libclang, libclc and the SPIR-V translator on the build machine. Panfrost compiles its helper shaders from OpenCL C with three programs built natively first (`build-v3d.sh`). `build/ci.sh` installs them on the riscos-crossdev image.
  - **The library is about 25 MB** (20 MB before). The few C library names panfrost uses that older programs don't export (`getpagesize`, `ioctl`, `mmap64`, `munmap`, `mprotect`, `perror`, `poll`, `random`, `strncasecmp`, `strncat`) are inside it, so programs linked with an older !MesaLibs still load it.
- **EGL, a surface the GPU presents, replotted from another thread (reported by the OpenJDK port):** NASA WorldWind's globe showed black. Java's Wimp thread replots the window with `eglPlotSurfaceRISCOS`, while the context is current on its event thread, which draws and swaps. The present needs the context, so the Wimp thread plotted the surface's sprite, and a presented surface's sprite had no picture. Programs that swap often, such as JoglCube, hid it. Now, once a presented surface is replotted from a thread where its context isn't current, each swap also reads the frame back into the sprite, not overlapped, and the GPU still presents it. Other programs are unchanged. The host harness checks this with a second thread's redraw loop.
- **EGL, a thread ending with a context current (reported by the OpenJDK port):** every JOGL program crashed at exit (pc 0). JOGL had destroyed its context from another thread, and the native thread that still had it current then ended. EGL's thread-exit handler flushed that context, but by then UnixLib had already taken the thread's other keys away, so OSMesa's dispatch read as none and glFlush jumped to address 0. A thread's end now only updates EGL's records, with no call into GL, OSMesa or RISC3D. Contexts and surfaces that were waiting to be destroyed go at the next EGL call from a running thread. The host harness checks this, with GL and OSMesa calls counted after the thread returns.

Fixes from an audit of the GPU library (libMesaGPU, Mesa 26.1.6) and its EGL side (17 Dec 2026):

- **Drawing from several threads:**
  - **A second thread's first `eglMakeCurrent`:** it no longer reads the first thread's GL context. Before, Mesa flushed the first thread's context from the second thread, and destroying a context from a thread with none current made the first thread's context current there too. A thread that ends with a context still set (Mesa's GL thread) also has its slot cleared.
  - **The shader disk cache's entries waiting to be written** are kept under a lock. Two threads compiling shaders at once could lose entries, read freed memory or free them twice.
- **Pi 4 (v3d): binning beside rendering** (20.3.5-28) waits for the GPU's writes in two cases it missed, which could give wrong geometry now and then:
  - a vertex shader sampling a texture through its tiled shadow copy (raster textures and EGL images over the program's memory, copied by the GPU just before the draw);
  - a texture written by a compute shader.
- **Memory the GPU drew into in place:**
  - When a surface's memory moves or is freed, the GPU library no longer keeps a frame mapping it as a spare, which could later be matched by address and drawn through.
  - A context moved to another surface is pointed at the new memory before its size changes. Before, the old memory was mapped at the new surface's height, past its end.
  - EGL lets go of the memory for the context that last drew there, even when it isn't current in the calling thread.
  - `eglSurfaceAttrib` (`EGL_WINDOW_SCALE_RISCOS`, and `EGL_SWAP_BEHAVIOR` on a screen-banks surface) refuses with `EGL_BAD_ACCESS` a surface bound in another thread, whose buffer it would have freed under that thread's drawing.
- **System variables read at every frame:**
  - The GPU library's etnaviv present switches and EGL's lock-surface and overlay switches are read once, or with OS_ReadVarVal, not with UnixLib's getenv at every swap.
  - UnixLib's getenv of a `$` name frees and remakes a shared buffer, which wasn't safe with other threads before UnixLib 5.0.3.14-rc8.
- **i.MX6 (etnaviv):**
  - **Uniform shadowing:** the uniforms written are forgotten at every flush, so a draw split by a full command stream gives the GPU its uniforms again. It's limited to GPUs without uniform buffers (the GC2000's kind).
  - **After `eglDestroyImageKHR`:** memory a renderbuffer or texture still draws into is still made right for the CPU after `glFinish` and fence waits.
  - **Fence waits:** the waits' image syncs run outside the images lock.
  - **CPU-cached staging buffers** are always mapped synchronised, so the CPU's writes reach memory before the GPU reads them.
  - **The KMS import case** is RISC OS only.
  - **Unaligned image memory:** `EGL_RISCOS_image_memory` on the i.MX6 says why it refuses memory whose rows aren't a multiple of 64 bytes, or that has no room for the height rounded up to 4.
- **Pi 4 (v3d), smaller:**
  - TFU copies and the timestamp query are no longer given stand-in buffers (V3DRender out of memory). The TFU isn't used on imported memory that ends too close for its 64-byte read-ahead.
  - The driver's start-up failure path no longer closes RISC3D's file number as a UnixLib descriptor.
  - V3DM$Why's per-draw bookkeeping only runs when it's set.
  - The `V3DM_THREADS` prototype knob is gone.
- **libdrm layer:**
  - **V3DM$Fences:** a read barrier after a published fence is seen done, safe set-up across cores, and reset when the module's file is closed.
  - **Polled waits** (`V3DM$GLThread`, `V3DM$PollWaits`) are never used on the i.MX6, whose Cortex-A9 has no generic timer to time them. Before, they were an undefined instruction there.
  - **RISC3D's GPU calls** are made again on EINTR or EAGAIN.
  - **`V3DM$Dump`** recognises only v3d's requests (it crashed on vc4 and etnaviv).
- **Test switches:**
  - **`V3DM$CallTime`** no longer wraps EXT_vertex_array's `gl*PointerEXT` (an extra count argument) as the core functions.
  - **`V3DM$GLThread`:**
    - each context's GL thread runs its own end-of-frame calls (they were shared by all contexts);
    - a read-back gives the frame last ended;
    - an older frame is no longer shown once after a pause.
- **Shader disk cache:**
  - The index is written whole or not at all (written to a new file, then renamed).
  - With no usable index, the size total is counted from the files, so the 64 MB limit holds after a crash or Alt+Break.
  - Eviction no longer skips directories with one or two entries.
- **Smaller fixes:**
  - EGL's glFinish conversion buffer is each thread's own.
  - Its `glGetString(GL_EXTENSIONS)` strings are kept for the program's life.
  - Some leaks are gone on out-of-memory paths (the GL thread's batches, a cache freed at creation still on the exit list, driconf tables when Mesa refuses the GPU), and the GPU library doesn't ask a refused GPU again.
- **Build and CI:**
  - The Mesa patch is applied with no fuzz in a directory of its own, and applied again whenever the patch changes (the tree records its sha256).
  - A build without `SHARED=1` removes an older build's shared libraries, so they can't be packaged as the new version.
  - `build/ci.sh` builds the shared libraries too (libMesaGPU.so.1 and its import check), unless `SHARED` is set empty.
  - The shader cache's identity covers the front end's sources and works in container builds.
  - The docs no longer claim vc4 for the Pi 1 and Zero (the library is ARMv7).

- New test program `gpu-regdraw` (in the mixed tests): a game-like GPU draw load (2,500 small draws a frame, uniforms and one or two vertex buffers), with the main thread's r0–r12, lr and condition flags checked between draws, while worker threads (on Multicore (MWC) worker cores, where UnixLib and MWC allow) wake each frame and make SWIs that core 0 runs for them. A changed register is reported with the value seen and whose value it was. Asked for by Multicore after 0 A.D.'s crashes on the ARMX6, where the main thread's registers or flags changed between two instructions in Mesa's draw code only with threads on the worker cores.

## 20.3.5-29: the i.MX6's Vivante GPU (etnaviv) presented by the GPU, and GPU presents for more of what programs show

This release is mostly for the i.MX6 (ARMX6) and its Vivante GC2000, driven by EtnaRender and the GPU library `libMesaGPU`, Mesa 26.1.6's etnaviv driver. Every RISC3D driver (V3DRender, VC4Render, EtnaRender) goes through libMesaGPU (Mesa 26.1.6); Mesa 20.3.5 (libOSMesa) is the software renderer only. In this release:
- the GPU now puts each frame on the screen, drawn straight into the layout EtnaRender shows, instead of the CPU reading it back and plotting it;
- lit geometry is no longer drawn white;
- pictures read back come from cached memory, about 6 times faster;
- uniforms that haven't changed aren't sent again;
- `EGL_RISCOS_image_memory` works there.

0 A.D.'s battle on the ARMX6 spends about 8 ms a frame handing work to EtnaRender 0.17, down from 19–20.

On every GPU:
- pictures a program writes itself (`EGL_KHR_lock_surface`) and programs that ask for an overlay where there isn't one are scaled and shown by the GPU's present;
- a GL window shows the frame just drawn after a pause;
- several GL windows on one context keep their pictures;
- `!MesaLibs` says its version (`MesaLibs$Version`);
- SDL takes files dropped on a program (David Sharp).

What you need: as for 20.3.5-28 (RISC3D 0.05 or later and V3DRender 0.31 or later on the Pi). On the i.MX6: EtnaRender 0.06 or later for the GPU's present, 0.14 or later to show the split-tiled frame without a staging copy, 0.15 or later for `EGL_RISCOS_image_memory`, and 0.17 for the cheaper submits. RISC3D 0.16's GPU calls are used where they're there, and the module's 'R' ioctls otherwise. Install `!MesaLibs` whole: 29's libEGL needs 29's libOSMesa.

Known: glbench on the ARMX6 takes about 11 ms a frame where it took 6 ms with an earlier test build; the cause hasn't been found.


- **On the i.MX6, `EGL_RISCOS_image_memory` works: the GPU draws into (or reads) the program's own memory** (from 29test22; it was listed there but always refused, `EGL_BAD_ALLOC`, as it used V3DRender's import). The memory is given to the GPU with `GEM_USERPTR` (EtnaRender 0.15 or later), as Linux's etnaviv does: the pixel engine draws into a tiled buffer of Mesa's and resolves it into the memory when the frame is flushed. The processor caches the memory, so its cached copy is dropped after `glFinish` or a fence's wait, and the program's own writes are cleaned out of the cache when the image is made and at each `glEGLImageTarget...` call. With an older EtnaRender it's refused as before.
- **On the i.MX6, uniforms cost less** (from 29test26; Mesa's etnaviv, GPUs without uniform buffers such as the GC2000): a draw whose uniforms have the same values as those last written to the GPU isn't given them again, nor stalled for (the GC2000 stalls its front end until the pixel engine is idle before loading uniforms), each stage on its own (a change to the vertex shader's uniforms no longer writes the fragment shader's); and the uniforms aren't copied into a GPU buffer at every change, nor the shader cache flushed, as GPUs without uniform buffers read them from the command stream. `V3DM$EtnaUniformsAll` writes them as before, to compare.
- **Pictures a program writes itself (`EGL_KHR_lock_surface` window surfaces, such as ReelEGL's) are shown by the GPU's present, scaled by the GPU, where RISC3D's driver offers one, instead of plotted by the CPU.** At each swap the picture is copied once into a GPU buffer, then the GPU scales it to the size it's shown at and the driver copies it into the screen (V3DRender on the Pi, EtnaRender on the i.MX6); redraws (`eglPlotSurfaceRISCOS`) present the same picture again. Elsewhere, or if the present is refused, it's plotted as before. `EGL$NoLockPresent` plots, to compare. (GPU library version 12: `presenter_create`, `present_pixels`.) (29test15: the first check, of the screen alone, now gives a pixel format: EtnaRender refused 29test14's check without one, so ReelEGL was never presented on the i.MX6.) Only a picture shown at another size than its own is presented (a render size, or a window scale): at its own size the CPU's plot costs less than giving it to the GPU (ReelEGL on the ARMX6: 12 ms a picture plotted, 22 ms presented); `EGL$LockPresent 1` presents at any size. (29test16: red and blue no longer swapped on the i.MX6.) On the i.MX6 the swap doesn't wait for the GPU's copy (29test17): the GPU scales and copies the picture while the program makes the next (ReelEGL: decodes the next frame), each picture written into the other of two GPU buffers, and the next present waits for the one before; `V3DM$PresentWait` waits at once, to compare. With EtnaRender 0.14 or later, which no longer holds the present while its CPU copies the window's ragged edges, that takes effect: ReelEGL at 2x on the ARMX6 plays at its full 30 pictures a second (20 with EtnaRender 0.12).
- **On the i.MX6, the frame EtnaRender presents is drawn by the GPU straight into a buffer in the pixel engine's own split 4x4-tiled layout** (from 29test18), which EtnaRender 0.14 resolves straight to the screen (its layout 7): before, Mesa drew into a split render buffer of its own and copied that into the plain 4x4-tiled buffer presented, one more full-picture pass on the GPU for every presented window and every scaled picture. GPUs with one pixel pipe keep plain 4x4 tiles. `V3DM$EtnaInStepLayout tiled` gives 29test17's layout (for EtnaRender 0.12 and 0.13, which copy a split source through their staging buffer).
- **A GL window the GPU presents shows the frame just swapped when the program draws after a pause** (from 29test20; Octave's figures on the Pi showed the one before, until the next swap). A swap shows the frame before it (overlapped, the GPU drawing the newest while the program makes the next) only while the program draws frame after frame (its swap before was under 100 ms ago); a swap after a pause shows its own frame. The last frame of a run of frames still reaches the screen at the next swap or redraw.
- **One context drawing several GL windows the GPU presents (Octave's figures): a window the context has left is redrawn with its last frame, not black** (from 29test21). Its frames were only on the GPU, and the Wimp's redraw of a window that isn't the context's current one plotted its sprite, which was empty. When `eglMakeCurrent` moves the context to another window, the one it leaves has its last frame read into its sprite first.
- The libraries of a build go together: 29's libEGL needs 29's libOSMesa (`r3d_present_pixels`, GPU library 12) (an older libOSMesa stops the program before it starts: Octave, putting only libEGL in its own library folder). Install `!MesaLibs` whole.
- **A program can tell which `!MesaLibs` it has** (from 20.3.5-29): `!MesaLibs` has a `VERSION` file (`riscos-mesa 20.3.5-29`), and its `!Boot` and `!Run` set `MesaLibs$Version` (`20.3.5-29`). Neither exists in 28 or older. For Octave, which can drop its workarounds for 28's present (a frame behind, black redraws) when it's 29 or later.
- The GitHub build (`build/ci.sh`) installs pycparser 2.22 with the GPU library's meson: Mesa 26's etnaviv needs it for its hardware database, and the riscos-crossdev 1.14 image hasn't got it, so the CI build stopped at the GPU library (`v3d FAILED`, "pycparser module >= 2.20 required") from the first push with etnaviv in it.
- `V3DM$Stats` names etnaviv's requests as etnaviv's (GEM_SUBMIT, CPU_PREP, WAIT_FENCE, ...) on the i.MX6: they were shown with v3d's names for the same numbers (SUBMIT_TFU, GET_PARAM, SUBMIT_CSD, ...).
- **A work area surface can be shown at any size:** with a render size (`EGL_RENDER_WIDTH/HEIGHT_RISCOS`, now allowed for work area surfaces), the surface is the render size and its work area size is the size it's shown at. So a program can draw or convert at its picture's own size and let EGL stretch it (the GPU where it presents, the CPU's plot otherwise); before, a work area surface could only be shown at a whole multiple (`EGL_WINDOW_SCALE_RISCOS`).
- **The devkit's `riscos/!MesaLibs` has its `Licences` file**, as the MesaLibs zip always had: ports that package the devkit's copy (ClassiCube's package.sh does by default) shipped it without (reported by ClassiCube).
- **A program that asks for a hardware overlay where there isn't one is shown by the GPU's present, scaled by the GPU, instead of plotted by the CPU** (SDL asks, to have its render size scaled). Where VideoOverlay isn't loaded (machines other than the Pi), or the overlay is refused for that size and mode, EGL now uses the present when RISC3D's driver offers it, and scales the frame on the GPU (V3DRender in its present; etnaviv in riscos-mesa's copy); before, such a window was always plotted. Where the overlay can be had, it's used as before. `EGL$NoPresentForOverlay` keeps the old behaviour, to compare. `EGL$OverlayStatus` now says "presented by the GPU (RISC3D's driver)" rather than naming V3DRender. (`EGL_OVERLAY_RISCOS` gives 0 for a presented window as for a plotted one; `EGL_PRESENT_RISCOS` tells them apart.)
- **EGL's present, reserve and import go through RISC3D 0.16's GPU calls** (`RISC3D_Present`, `RISC3D_Reserve`, `RISC3D_Import`), with the program's RISC3D context, so each driver answers them its own way (V3DRender 0.61, EtnaRender's present, VC4Render 0.07's reserve). Where a call gives -ENOTTY (the driver doesn't offer it, or RISC3D 0.15 or older doesn't know the SWI), that's remembered and the request goes to the module's 'R' ioctl as before, so nothing changes with older modules. `V3DM$NoGPUCalls` uses the ioctls only, to compare.
- **On the i.MX6, a picture read back from the GPU (glReadPixels, EGL plotting a window it doesn't present, pixmaps) comes from a cached buffer** with EtnaRender 0.09: the ARM reads it about 6 times faster a word at a time (228 against 38 MB/s on the ARMX6). Mesa's etnaviv makes its staging buffers with `ETNA_BO_CACHED`, and a read transfer uses one; CPU_PREP and CPU_FINI (already around every transfer) keep the caches in step. Buffers the CPU only writes stay write-combined. With an older EtnaRender a cached buffer is write-combined, as before.
- **On the i.MX6's Vivante GPU (etnaviv), lit geometry is no longer drawn white** (YSFlight's planes, glestest's ES 1.1 cube, egltest's GL 2.1 cube). Mesa's fixed-function lighting writes a vertex's colour in two parts, its alpha and then its lit red, green and blue; etnaviv's compiler gave each write an output register of its own, and the one passed on held the alpha (1) in every channel. riscos-mesa's patch to Mesa now has etnaviv write outputs to temporaries and store each once, whole, at the end, as other drivers do. Only etnaviv's compiler changes; v3d and vc4 are untouched. Found with Mesa's GC2000 drm-shim on the host (the shader dump shows `VARYING_SLOT_COL0` in two registers before, one after).
- **SDL: files dropped on an SDL program become `SDL_DROPFILE` events** (David Sharp, pull request #7). A file dragged from the Filer onto the program's window or its icon bar icon arrives with its RISC OS name, and with the window it landed on (none for the icon bar). Directories and applications aren't taken, and nothing is taken while the program has turned `SDL_DROPFILE` off, so the Filer leaves those alone. Not yet: a drag from another program's save box (`Message_DataSave`).
- **SDL's icon bar menu** (David Sharp, pull request #6): the menu is placed clear of the icon bar when it has options; Info values and `SDL_RISCOS_MENU_OPTIONS` are read whole however long they are; the Info box shows hints set after the menu first opened, and its fields are no wider than 1200 OS units or the screen. `docs/porting/sdl2.md` describes the menu.
- **A program that exits while another thread still has a context current no longer crashes at the end** (OpenJDK's JOGL: SIGSEGV at pc 0 after `System.exit`, on a JVM thread). EGL releases a thread's contexts when the thread ends, flushing as `EGL_KHR_context_flush_control` asks; but threads still alive when the program exits are ended by the C library after the shared libraries may have been finalised, so that `glFlush` went through a cleared GOT slot. Once the program has started to exit (an `atexit` handler EGL registers when first used), a thread's end no longer calls into GL.
- **On vc4 (Pi 1–3) a window whose width isn't a multiple of 16 pixels is no longer drawn skewed** with `V3DM$Fake vc4` or VC4Render. The colour buffer the CPU reads back was made with rows rounded up to 64 bytes, but vc4's hardware takes a raster buffer's row length from the width (a whole micro-tile: 4 pixels at 32 bits a pixel, 8 at 16), so each row after the first started in the wrong place. The rows are now the hardware's length, as Mesa's own linear buffers are (reported by VC4Render).
- **On the i.MX6's Vivante GPU (EtnaRender), the GPU now puts each frame on the screen** instead of the CPU reading it back from uncached memory and plotting it, which kept the CPU at 100% (EtnaRender 0.06's present, through V3DRender's 'R' 4 with EtnaRender's source layouts). The frame is resolved first (tile status, and the separate render buffer some layouts need; a frame whose tile status was resolved in place is presented: 29test3 refused every frame after a fast clear, so nothing was presented; and the window is drawn into the GPU's own buffer, which EGL asks for before presenting and which only V3DRender was allowed until 29test9, so EGL plotted every frame after a successful probe). A window's frame is copied by the GPU in step with the screen first (EtnaRender's resolve engine copies only when the window's place is a multiple of 16 pixels across and 4 down; otherwise its CPU copied the whole frame: 8 fps for a 640x480 window in 29test9); `V3DM$EtnaInStep 0` presents the frame as it is, to compare. A frame shown at another size (a render size, or a window scale) is scaled in the same copy by the GPU's 3D engine (bilinear, or nearest for whole multiples), so it's presented too: EtnaRender's present, on the resolve engine, can't scale. And the copy is made in a context of its own, so the newest frame's jobs go after the present of the one before, and the GPU draws that frame while the program makes the next, as v3d's overlapped present does (`V3DM$EtnaOneContext`: as before, to compare). The in-step buffer is plain 4x4 tiled (`DRM_FORMAT_MOD_VIVANTE_TILED`), which EtnaRender 0.12 resolves straight to the screen without its staging copy (2.6 against 5.2 ms a 640x480 present); `V3DM$EtnaInStepLayout 0` leaves the layout to Mesa, to compare, stays in Mesa's tiled, supertiled or split layout, and is given to EtnaRender with its fence, which EGL waits for before the Wimp draws anything else there. Mesa's RGBA buffers are stored B, G, R, A by the pixel engine, and are described that way. Scaled surfaces are still plotted, as EtnaRender doesn't scale, and EtnaRender 0.05 or older refuses the present, so the frame is plotted as before. `V3DM$NoEtnaPresent` turns it off, to compare.

## 20.3.5-28: the GPU bins one frame while it renders the last, and tests of Mesa's GL thread on a second core

Natively on a Pi 4, the GPU now bins a frame (sorts its triangles into tiles) while it is still rendering the frame before, for programs whose vertex shaders read textures the CPU fills: in 0 A.D.'s fight the two ran together for 68% of the binning time and the frame rate rose about 7%, with the same picture. The rest is off by default, for testing with the Multicore module (MWC): Mesa's GL thread on a second core (`V3DM$GLThread`), GPU waits answered without a request from V3DRender 0.59's published fences (`V3DM$Fences`), presents copied by the GPU's compute engine (`V3DM$PresentCompute`), and a measure of the time spent inside Mesa's GL functions (`V3DM$CallTime`).

What you need: as for 20.3.5-27 (RISC3D 0.05 or later and V3DRender 0.31 or later). `V3DM$Fences` needs V3DRender 0.59 or later; `V3DM$GLThread 1` and `V3DM$PollWaits` need the MWC module and a program linked with UnixLib 5.0.3.13 (without them the GL thread shares core 0). On RISC OS on Linux (ROL), libMesaGPU 20.3.5-27 and later need NativeSupport 0.51 or later (riscos-support 1.0.0095-1): earlier ones mistook part of its relocation table for code.

- **v3d: a frame's binning no longer waits for the last frame's render just because a vertex shader samples a texture.** Mesa's v3d makes any job with a vertex-shader texture bin only after the last submitted job has finished (in case the texture was rendered into), rather than tracking which textures were. riscos-mesa now waits only when one of those textures has been written by the GPU (rendered into, written by the TFU or by a shader); textures the CPU alone fills don't make it wait. In 0 A.D.'s fight, with its frames reaching the GPU while the last was still on it 86% of the time, bin and render had still never run at once. With 28test15 every job's binning was let run beside the last job: in 0 A.D.'s fight bin and render then ran together for 68% of binning time and the fight gained about 7% (1.5–2.5 frames a second), the two sharing the GPU's shader units and memory; the picture was unchanged. `*Set V3DM$BinWait 1` restores Mesa's rule, to compare. `V3DM$GLThread`'s lines gain a seventh: jobs a frame, how many had their binning wait, and how many were let run beside the last job.
- **`*Set V3DM$CallTime 1` measures how much of a program's time goes inside Mesa's GL functions** (on the GPU): the busiest ones (draws, uniforms, binds, state changes, uploads, and those that give a value back) are counted, one call in 16 of each is timed, and every 5 s a line per function and the totals go to stderr. For deciding whether moving Mesa's work onto another core (Mesa's glthread, with MWC) can pay for a program such as 0 A.D.
- **`*Set V3DM$Fences 1` (a test, off by default; V3DRender 0.59 or later): GPU waits answered from published fences.** V3DRender 0.59 publishes, in memory every task can read, the last job finished on each GPU queue and, for each program, every sync object's and buffer's last job. A wait whose work is done is now answered from that, in user mode, without a request: a GL fence wait (the four requests it took become none), a sync object wait and a buffer busy check. From a thread on an MWC worker core a request goes to core 0 and waits there for the program's turn (a web browser's compositor: 150–250 ms a fence wait). Waits whose work isn't done are made as before, after watching the fence for up to `V3DM$FenceSpin` ms (2) on a worker. A program that imports memory in its application slot keeps asking (V3DRender doesn't hold the published fence back for its cache work there). The present's own waits are answered the same way (V3DRender publishes PRESENT's out_sync too). `V3DM$Stats` gives a line of how many waits were answered each way.
- **`V3DM$GLThread`'s lines: a sixth,** "at the swaps the GL thread had N batches still to run (about X ms of its work); as it ended frames, the GPU still had our last job Y% of the time", to show whether a frame reaches the GPU while the one before is still on it (so its binning can run beside that one's render) or only after the GPU has gone idle. `glestest -n` leaves out the `glFinish` before each swap, so frames queue up as a game's do.
- **`*Set V3DM$PresentCompute 1` (a test, off by default): presents copied on the GPU's compute engine.** A present at the frame's own size is sent as a 1:1 bilinear scaled one, which V3DRender (0.38 on) runs as a compute job; at 1:1 the pixels are the same. A plain present's copy is a render job and runs in order behind whatever render job is queued or running: with the GL thread that's the next frame's, so in 0 A.D.'s fight the present waited 11–13 ms, with two colour buffers or three, for a copy of 1–2 ms. If V3DRender refuses it, the present is made as usual. A line on stderr says when it's first used.
- **`*Set V3DM$PollWaits 1` (off by default): every thread on an MWC worker core polls its GPU waits**, as `V3DM$GLThread`'s thread does, instead of only that thread. A GPU wait made from a worker is forwarded to core 0 and sleeps there in the GPU module, holding core 0 and queueing the program's other forwarded calls behind it; polled, each check returns at once. For programs whose own threads make GL calls from workers (a web browser's compositor, for one).
- **`*Set V3DM$GLThread 1` (a test, off by default): Mesa's GL thread.** A GPU context's GL calls are recorded by the program's thread and carried out by a thread of Mesa's own (Mesa's glthread), so Mesa's work on draws overlaps the program's next work. With `1` that thread asks for a Multicore (MWC) worker core, given UnixLib 5.0.3.13 and the MWC module (without them it shares core 0); `2` keeps it on core 0. Its GPU waits are made by polling while it's on a worker (`*Set V3DM$WorkerPoll <µs>`, 100 by default), since a wait forwarded to core 0 would hold the program's own thread there. A line on stderr says which way it went, and every 5 s three more say where a frame's time went: the GL thread's batches and its GPU requests (busy checks, waits, submits), and the program's thread's waits for it (the queue full, or a sync such as the swap). Waits on a worker check again after 10 µs, then 20, 40 and so on up to `V3DM$WorkerPoll`: with a flat 100 µs a GPU wait of a few µs cost over 100 (0 A.D., 28test3). A buffer or texture the GPU hasn't been given since it was made (or found idle in the buffer cache) is no longer waited for at all: each of 0 A.D.'s `glBufferSubData` pieces into freshly orphaned storage was costing the GL thread a request to the GPU module, which on a worker goes through core 0. A fourth line names what the GL thread's waits were for (buffer, texture, CL...). **Swaps don't wait for the GL thread** (28test6): for a frame the GPU presents whole, the frame's end (its jobs sent to the GPU, the colour buffers changing places) is queued on the GL thread after the frame's calls, and the swap presents the frame before, which the GL thread ended at the last swap; so the program makes its next frame while the GL thread draws this one, a frame later on screen (as overlapped frames already are). `*Set V3DM$GLSwap 0` makes swaps wait as before, to compare. Anything else (a read-back, damage rectangles, the stats panel) still waits for the GL thread. Up to 254 batches of recorded calls (8 KB each, 2 MB allocated when the GL thread starts) may now wait for the GL thread, where Mesa allows 6, so a program records a whole frame without waiting for it (0 A.D.'s fight is 190–240 batches; with 6 its thread waited 11 ms a frame). `*Set V3DM$GLQueue <n>` sets the limit, 2 to 254. At the swap the program's thread waits for the frame before in user mode, reading the GL thread's signal, for up to `V3DM$GLSpin` ms (`0`, the default since 28test11, sleeps as before: MWC 0.19 serves the GL thread's requests inside V3DRender's marked waits, which in 0 A.D.'s fight was as good as polling and left core 0 the 10% the polling took): asleep in UnixLib's condition wait, core 0 is inside a SWI, so a request the GL thread forwards from its worker meanwhile waited until the sleep ended (2 a frame waited 1–10 ms in 0 A.D.'s fight, by MWC 0.16's counts), and the GL thread was ending the very frame the swap waited for. A fifth line gives the swap's wait. The swap's present is waited for the same way, by asking the GPU module with no time to wait until it's done: in the module's own wait core 0 is inside a SWI, so the GL thread's forwarded requests waited there instead (0 A.D.: the swap 17 ms with the GL thread, 1.5 without; MWC 0.18 found core 0 in V3DRender's wait). The fifth line gives that too. `*Set V3DM$GLFrames 3` (with `V3DM$GLThread`) keeps a third colour buffer and shows the frame two behind, so its GPU work has had a whole frame more to finish and the present rarely waits for it: the program's thread gets that wait back for its own work, for a frame more delay on screen. v3d can now map buffers from one thread while another draws, as glthread needs. The library asks UnixLib for MWC through weak names (`pthread_attr_setmwc_np`, `pthread_attr_init`, `pthread_attr_destroy`): with an older UnixLib they're absent and nothing changes, so no new UnixLib imports. A program linked statically must export them (`-Wl,-u,pthread_attr_setmwc_np -Wl,-u,pthread_attr_init -Wl,-u,pthread_attr_destroy`). On the owner's Pi 4 with MWC 0.14, test programs linked with riscos-crossdev 1.15-mwc1 drew correctly with `1` (the thread on a worker) and `2`; a small program's calls then cost the program's thread 1 to 3 µs each rather than up to 190 µs. A worker thread that grew the heap past the WimpSlot faulted with MWC 0.14; MWC 0.15 (or a program linked with UnixLib 5.0.3.13-rc19) fixes it: with MWC 0.15 loaded, the same test ran with an 8000K slot, growing it 12 times.

## 20.3.5-27: other threads run during GPU waits, EGL fences on the GPU, and Mesa's vc4 and etnaviv drivers

Natively on a Pi 4, a threaded program's other threads now get the processor while one waits for the GPU, and the waiting thread gets it back as soon as the GPU is done (with V3DRender 0.52's `sleep on` and a program linked with UnixLib 5.0.3.13-rc12). EGL fences made in a GPU context are the GPU's own rather than a `glFinish`; `eglGetProcAddress` finds the GL functions only Mesa 26 has; a GL view placed in a window's work area is shown by the GPU; and programs that draw with `glBegin`/`glEnd` show their drawing in a window again. SDL windows with vsync lose less to their sound threads, and SDL's icon bar menu grows Info, Help and options (David Sharp). The GPU library also carries Mesa's vc4 and etnaviv drivers, for VC4Render and EtnaRender, and can have a program's GPU memory claimed when it starts (`V3DM_RESERVE`).

What you need: as for 20.3.5-26 (RISC3D 0.05 or later and V3DRender 0.31 or later). Letting other threads run during GPU waits needs V3DRender 0.52 or later with `*V3DRender sleep on`, and the program linked with UnixLib 5.0.3.13-rc12 or later; **turn `sleep on` only once this !MesaLibs is installed**, and check with `*SOMStatus` that an older one has gone from memory (SOManager keeps a library 30 minutes after its last use). `V3DM_RESERVE` needs V3DRender 0.49 or later; older ones refuse it and nothing changes. Update !MesaLibs and restart. Programs linked mixed against an earlier !MesaLibs keep working. Developers: relink static programs with the new devkit, using riscos-crossdev 1.14.

- **A program's other threads can run while it waits for the GPU** (natively on a Pi 4). The GPU modules wait for the GPU inside their SWI, and UnixLib switches threads only on the way back to user mode, so `glFinish`, fence waits and the window's present held the whole core for as long as the GPU took (the web browser lost 1 to 2 s in 5 that way). With V3DRender 0.52 or later set to `*V3DRender sleep on` (or RISC3D's "Let other threads run during GPU waits") and a program linked with UnixLib 5.0.3.13-rc12 or later, a GPU wait ends early so UnixLib can run the program's other threads until the GPU is done, and the GPU library makes the request again: a request answered EINTR or EAGAIN is now repeated, as Linux's libdrm does, with absolute deadlines unchanged and relative timeouts counted down. On the owner's Pi (`ctxbench`, 1536x921 frames waited for with `glFinish` while a second thread did CPU work): the second thread got 51% of its speed with `sleep off` and 102% with it on, and the frames went from 9.81 ms to 5.20 ms, the GPU's own time, because the waiting thread no longer waits for a 2 cs tick to get the processor back. **`*V3DRender sleep on` needs this !MesaLibs:** an older one takes the early end as an error. Long waits are also made in slices that end in user mode (`*Set V3DM$WaitSlice <ms>`, 2 by default, 0 for one wait), which lets UnixLib switch during waits longer than its 2 cs tick even without `sleep on`; it made no measurable difference to short waits. `V3DM$Stats` and `V3DM$Trace` count a wait once. No new UnixLib imports.
- **EGL fences made in a GPU context are the GPU's own** (GPU library interface 11). `eglCreateSyncKHR` used to call `glFinish` under EGL's lock, reading a pbuffer back too: the program's thread waited for all the GPU's work, and its other threads couldn't use EGL meanwhile. Now making a fence submits the context's work and returns; `eglClientWaitSyncKHR` and `eglWaitSyncKHR` wait for that work only, with EGL's lock released. On the owner's Pi 4 (`ctxbench`, a 256x256 tile then a fence): making one went from 134 µs to 42 µs of CPU. For the web browser's GPU tile painting, which uses them. Software contexts are unchanged.
- **`eglGetProcAddress` finds the GL functions only Mesa 26 has** (the web browser: `glClearTexImageEXT`, `glClearTexSubImageEXT`, `glMultiDrawArraysIndirectEXT` and `glMultiDrawElementsIndirectEXT` came back NULL, though GL_EXT_clear_texture and GL_EXT_multi_draw_indirect were in a GPU context's GL_EXTENSIONS, so its graphics library gave up on the GPU). Names were looked up only in Mesa 20.3.5's dispatch, which has no slot for them; now a name it doesn't know is asked of the GPU library (`r3d_gpu_get_proc`, in libOSMesa). Such a function works only in a GPU context, which is the only kind that lists its extension.
- **A GL view placed in a window's work area is shown by the GPU too** (natively on a Pi 4), when it's the only EGL surface in its window: until now only surfaces filling the visible area were, and work area ones were read back and plotted. For a video player's picture with its controls as icons below it (ReelEGL, which had to put the picture in a child window of its own). It scrolls with the work area; the part on screen is copied, and a window scale goes through the GPU's scaling. With more than one EGL surface in a window they're plotted as before, so they stack correctly.
- **`eglPlotSurfaceRISCOS` in a program's own redraw loop now shows a surface the GPU presents** (since 20.3.5-24 it plotted the surface's sprite, which the GPU doesn't draw into, so such a redraw showed an old or empty picture). The GPU copies each rectangle at once; with the context not current, or the present refused, the frame is read back and plotted. `eglRedrawWindowRISCOS` was right already.
- **Programs that draw with `glBegin`/`glEnd` showed only their `glClear` in a window on the GPU** (since 20.3.5-25, with overlapped frames). Mesa keeps immediate-mode vertices (and `glBitmap`'s cache) back until something flushes them; the GPU library swapped the two colour buffers first, so they were drawn into the next frame's buffer and cleared away. Found with David Sharp's `vsyncsnd`, whose window showed one flat colour. The library now sends that drawing before the frame ends (and before RISC3D's stats panel is copied on). `V3DM$Overlap 0` was the workaround.
- **Less cost per GL call when several threads draw:** the GPU library finds each thread's current dispatch and context in a small table by `pthread_self` rather than through two `pthread_getspecific` lookups (UnixLib walks a list for each). On the Pi: 197 to 174 ns a call with two threads; the rest is Mesa 20.3.5's own lookup in libOSMesa.
- **SDL in a desktop window with vsync on loses less to the program's sound threads** (David Sharp: Doom 3 in a window fell into stretches of about 10 fps in busy rooms with vsync and sound on; his `vsyncsnd` lost 16%). EGL's window swap now waits for the vsync by watching the vsync counter from user mode rather than in `OS_Byte 19`, where UnixLib couldn't switch to the program's other threads, and SDL no longer paces a window to a 60 Hz timetable of its own when EGL times the swap to the vsync itself (the two could fall out of step and cost up to a frame). On the owner's Pi 4, `vsyncsnd` (800x600 window, vsync and sound on): 35.3 fps with 20.3.5-26, 39.6 now; vsync alone 40.0, now 44.4. SDL can also spend its own wait in short sleeps that let the program's threads run (`SDL_RISCOS_WAIT_THREADS` "1"); it made no difference in that test, so it's off by default. Full screen is unchanged.
- **SDL's icon bar menu has Info and Help beside Quit, and up to four ticked options** (`SDL_RISCOS_MENU_OPTIONS`, "Label=Variable;..."); it is as wide as its longest item. A program whose name is its `!App` directory is taken as that application; the pointer stays hidden over the game after F12's command line; a window left partly off a smaller new desktop is moved back on (David Sharp, pull request #5, from his dhewm3 port). The menu's variables and Help use SWIs, so libSDL2 needs nothing new from UnixLib.
- **The GPU library now carries Mesa's vc4 and etnaviv drivers beside v3d**, for VC4Render (Pi 1, 2, 3 and Zero) and EtnaRender (i.MX6's Vivante GPUs). The library picks the driver from the DRM device RISC3D lists ("v3d", "vc4" or "etnaviv"), so a program linked once with libMesaGPU draws on any of the three. Neither module has run on its GPU yet, so these are untried on real hardware.
  - **vc4 and etnaviv frames are read back:** their modules have no present, imported memory or sync objects. vc4's colour buffer is made CPU-cached (VC4Render 0.04's `DRM_RISCOS_BO_CPU_CACHED` on vc4's `CREATE_BO`); EtnaRender 0.01's buffers are all uncached.
  - **For both:** their mmap, munmap and close go to the GPU module's file, not UnixLib's (as v3d's); vc4 imports a colour buffer by handle; etnaviv's absolute timeouts are on the module's clock (OS_ReadMonotonicTime), its device is made on the module's file without dup(), and its shader cache is keyed by the library's identity, as v3d's. `drmCommandWrite`, `drmCommandRead` and `drmCommandNone` are new in the libdrm layer. etnaviv's Rust assembler isn't built (not needed to draw).
  - **`V3DM$Fake vc4` and `V3DM$Fake etnaviv`** stand in for VC4Render and EtnaRender (a Pi 3's V3D 2.1; an i.MX6Q's GC2000 rev 5108), so the drivers' ARM side can be run on any RISC OS machine.
  - **No new UnixLib imports:** `os_dupfd_cloexec` (vc4's and etnaviv's fence descriptors) is refused on RISC OS rather than calling `fcntl`. libMesaGPU.so.1 grows from 18.7 MB to 19.4 MB.
- **`*Set V3DM$Reserve <MB>`: a program can have its GPU buffer memory claimed when it starts** (V3DRender 0.49's `DRM_IOCTL_RISCOS_RESERVE`). Making a GPU buffer mostly waits for RISC OS to hand over its pages, about 60 µs a page on a quiet desktop and more under load. The web browser's first page load spent about 3 s on it. With the variable set (in a program's `!Run`, say), the GPU library asks V3DRender to claim that much when it opens the GPU, so the program's first buffers cost nothing: on the owner's Pi, V3DRender measured 3.9 ms a buffer without it and 0.1 ms with 64 MB claimed, about a second at start. 1 to 1024 MB; nothing changes with an older V3DRender, which refuses the request. With `V3DM$Stats` or `V3DM$Trace`, a line on stderr says what was claimed. On the owner's Pi, `gpu-glestest` with `V3DM$Reserve 64`: V3DRender 0.49 had 64 MB claimed ahead at the start and made 15 of the program's buffers from them; V3DRender 0.46 refused the request and the program ran as before (58-59 fps either way).
- **`V3DM_RESERVE` (no `$`): the same, for one program only.** UnixLib sends any name with a `$` to RISC OS, so `V3DM$Reserve` is seen by every GPU program started while it's set. `V3DM_RESERVE` is read first, from the program's own environment (and its children's): a program calls `setenv("V3DM_RESERVE", "64", 0)` before EGL starts and nothing else on the machine claims. Set to `0`, it turns a system-wide `V3DM$Reserve` off for that program. The stderr line names the variable it read. No new UnixLib imports. On the owner's Pi with V3DRender 0.49 (`gpu-glestest`, mixed): `V3DM_RESERVE 64` claimed 64 MB; `V3DM_RESERVE 0` with `V3DM$Reserve 64` claimed nothing; neither set, nothing.
- **Before the reserve is claimed, the GPU library grows its stack by 64 KB** (`V3DM$ReserveStack <KB>`, 0 turns it off). On the owner's Pi with V3DRender 0.49, a program whose stack needed a new page just after a reserve that had to claim fresh pages died with "ARMEABISupport could not handle an abort" (at its first shader build): 4 of 4 runs started right after `*V3DRender pool 0`, against 0 of 4 with the stack grown first and 0 of 3 without the reserve. The cause is with V3DRender's owner; this keeps programs that set a reserve safe until then.
- **When RISC3D lists a GPU but the GPU library can't use it, the program says why,** once, on stderr ("riscos-mesa: drawing in software: …", with the GPU module's own error, such as V3DRender's "There isn't 4 MB of contiguous memory for the GPU's page table"), and `!MesaLibs.GPUProbe` gives it as a `fallback:` line. Until now such a program drew in software with nothing to show why. Machines without a GPU stay silent.
- **RISC3D's stats panel no longer says "Drawn in software" when the driver simply gives no figures** (RISC3D client 0.13-5): Linux3D before 0.07 (all of RISC OS on Linux so far) and V3DRender before 0.44. It now names the driver and says the driver gives no figures.
- **`V3DM$Why 2` says what each GPU job draws into and samples:** after the line `V3DM$Why 1` prints, the job's draws (how many blended), its tiles and tile size, 4x MSAA, double buffering, which buffers it loads, stores and clears, its colour and depth buffers' formats and layouts, and each texture its draws sampled (size, format, layout, levels, and whether it is imported or shared memory). For finding why the same-looking jobs cost the GPU different times.

## 20.3.5-26: frames overlapped on the GPU, compiled shaders kept on disc, and RISC3D's stats panel

Natively on a Pi 4, the GPU now draws one frame while the program makes the next: 0 A.D. went from 23-24 to 41-42 fps in a 1024x768 window. Compiled shaders are kept on disc (`<Choices$Write>.MesaLibs.ShaderCache`), so a program that builds the same GLSL again takes it from there: 40 programs ready in 241-277 ms against 896 ms. RISC3D's stats panel (frames a second, frame times, and the GPU's load, memory, clock and temperature) can be shown over any program's frames, full-screen games included: `*Set RISC3D$HUD on`, RISC3D's Configure page, or Ctrl+Shift+H. SDL windows are presented unscaled and every frame is shown; SDL with vsync waits less in the swap. Texture uploads and indexed draws from client memory cost the CPU less (NEON). The GPU's tile memory starts at 4 MB, which ends the GPU resets 0 A.D. saw, and a frame that doesn't start with a full colour clear no longer loads the last frame's picture first.

What you need: RISC3D module 0.05 or later and V3DRender 0.31 or later, as before. Full screen with overlapped frames needs V3DRender 0.43 or later, which no longer runs out of GPU memory there. For the stats panel's GPU figures, RISC3D 0.12 or later (the panel itself needs nothing new). Update !MesaLibs and restart. Programs linked mixed against an earlier !MesaLibs keep working (a 20.3.5-24 program was run with this one). Developers: relink static programs with the new devkit, using riscos-crossdev 1.14.

- **RISC3D's stats panel over programs' frames** (RISC3D client 0.13-4, `risc3d/lib/r3d_hud.c`, in libOSMesa). It shows frames a second, frame times with a graph, and, from RISC3D 0.12 on, how busy the GPU is, this program's share, GPU memory, the clock and the temperature. It's drawn into the frame as EGL's swap shows it, so it appears over full-screen games and never takes a click. The user turns it on with `*Set RISC3D$HUD on` (or a corner: `top-right`, `bottom-left`, `bottom-right`), with RISC3D's Configure page, or with Ctrl+Shift+H at any time; `off` disables it. It's in every program using EGL, SDL included. A frame drawn in software says so (client 0.13-4's `r3d_hud_software`), rather than naming the GPU's driver.
  - **On the GPU**, the panel is copied into the frame by the GPU (GPU library interface version 10, `overlay`), before the frame ends.
  - **In software, or a GPU frame read back,** it's blended into the frame in memory. Then what was under it is put back after the frame is shown, so a program that keeps its picture between frames (preserved contents, damage rectangles, SDL's framebuffer) never sees it. A frame with damage rectangles is shown whole while the panel is on.
  - It isn't drawn on frames shown on a display plane, or single-buffered straight onto the screen.
  - The client's clock is the monotonic centisecond timer (`osmesa/r3d_compat.c`), so libOSMesa needs nothing new from UnixLib.
  - On the owner's Pi 4 with RISC3D 0.33, mixed `gpu-glestest` (a window the GPU presents, overlapped) and `glestest` in software both showed the panel upright at the top left at 58-59 fps, as fast as without it. EGL host harness: 662 checks, with a new test of a software window (the panel shown, the surface's pixels put back, damage, off).
- **On the GPU, an overlapped frame no longer loads last frame's picture into every tile** when it doesn't start with a full colour clear. EGL leaves the back buffer undefined after a swap, and frames overlap only when nothing reads the old contents, so the GPU library now tells Mesa so (`invalidate_resource`). 0 A.D. found the load (its sky is drawn instead of a clear): about 1.3 ms a frame at 1440x900. `*Set V3DM$KeepColour 1` loads it as before, to compare. (Not yet measured on the Pi: 0 A.D. now clears colour itself.)
- New test `uploadrace`: a texture changed while the GPU is still drawing with it, by the CPU (whole, half its rows, or with mipmaps) and by the GPU (a framebuffer object read by a vertex shader in the next draw), every pixel checked. On the owner's Pi 4, all four kinds were right in 280 rounds, about 60 ms of drawing each, run against an upload made straight after the draw was submitted. Asked by 0 A.D., which saw a one-off hard line in its terrain with the LOS texture read at the vertex.
- **`MESA_SHADER_CACHE_SHOW_STATS` prints at exit too**, for programs that end without destroying their GL screen (0 A.D.), where the cache's own exit handler writes it.
- **On the GPU, compiled shaders are kept on disc** (Mesa's own shader disk cache, turned on: `v3d/patches`). A program that compiles the same GLSL again, in a later run or another program, takes it from `<Choices$Write>.MesaLibs.ShaderCache` instead of compiling it. This covers both GLSL's own compile and link, and the v3d compiler's GPU code. The cache is limited to 64 MB, after which the least recently used entries go. It can be changed with Mesa's own variables: `MESA_SHADER_CACHE_DIR` (another directory, as a RISC OS path), `MESA_SHADER_CACHE_MAX_SIZE` (for example `128M`), and `MESA_SHADER_CACHE_DISABLE true` (off). `MESA_SHADER_CACHE_SHOW_STATS` reports hits and misses at the end. Asked for by the web browser, whose GPU drawing makes many programs. What changes for RISC OS:
  - **One file an entry** (Mesa's multi-file cache), the only kind that works with more than one program at a time. The other two keep their files open for the program's life (RISC OS then refuses them to every other program), and need `flock`, which UnixLib doesn't have. RISC OS lets only one handle have a file open for writing, which serves as the lock between two programs writing the same entry. A file is closed before it's renamed into place.
  - **New entries are written when the program finishes with the GPU or exits**, or once 8 MB is waiting. On the owner's Pi 4's SD card, making a cache file costs about 13 ms (create, write, close), and a program makes about 4. Written as they were made, that made a first run 4.5 times slower than with no cache. With the writes put off, on the owner's Pi 4 a first run took 929 ms against 896 with the cache off, and the program then spent 2.5 to 3.5 s at exit writing 160 entries. A program stopped with Alt+Break loses the entries it hadn't written. There's no writer thread, so nothing depends on a thread getting time between Wimp polls.
  - **The index** (Mesa maps it shared, which UnixLib can't) is read in at start and written back, only if it changed, after the entries. Its size is 8192 keys (160 KB), against Mesa's 65536 (1.3 MB). With two programs at once, the last to finish writes its copy, which can only lose "seen this shader" hints and leave the size total approximate.
  - **Files through RISC OS's own calls** (`OS_Find`, `OS_GBPB`, `OS_File`, `OS_FSControl`), not UnixLib's, and Mesa's other cache kinds left out. So the GPU library needs nothing new from UnixLib, and mixed programs linked against an earlier `libMesaGPU.so.1` still run with it (they export only the UnixLib functions their libraries needed when they were linked; `build-shared.sh` checks).
  - **The cache's identity** is Mesa's version, a hash of the RISC OS patch, and the commit (`build/build-v3d.sh`), in place of an ELF build-id note, which can't be found at run time. So a new GPU library never takes an older one's shaders.
  - With the cache, Mesa also offers `GL_ARB_get_program_binary`.
  - New test `cachetest` (and `gpu-cachetest` in the mixed tests): it builds, draws and checks a set of GLSL programs and times each step. Run it twice: the second run should find them all. On the owner's Pi 4, 40 programs took 896 ms with the cache off, 929 ms the first time with the cache, and 241 to 277 ms from the cache (3.2 to 3.7 times quicker). This was the same with `MESA_SHADER_CACHE_DIR` set to a RISC OS path and with the default directory, and every colour was right in all seven runs. A mixed `gpu-cachetest` against !MesaLibs 20.3.5-25test11 used the cache too (978 ms, then 289 ms), and 20.3.5-24's mixed `gpu-glbench` ran with that !MesaLibs.
- **The GPU library's Mesa part is now built with riscos-crossdev 1.14's compiler.** Its meson build directory, made before the move to 1.14, had kept 1.11's GCC and headers, so 20.3.5-24's `libMesaGPU` had Mesa compiled by 1.11, though linked with 1.14 like everything else. 20.3.5-24's note said 1.14 for the whole build, which was true for everything else. The build now passes meson's own Python to `meson setup`, as it already did to ninja, so a fresh build directory works.

- **On the GPU, frames overlap** (on by default from 25test9; `*Set V3DM$Overlap 0` turns it off). On the owner's Pi 4 with V3DRender 0.43, 0 A.D. went from 23-24 to 41-42 fps in a 1024x768 window, and from 13 to 17 full screen at 1920x1200 (where the GPU is now busy over 4 s of every 5), with no buffers made new. A window the GPU presents waits in its swap for the frame's own drawing, and then for the copy (V3DRender, measuring YSFlight: about 4 ms a frame with the CPU idle, then the GPU idle while the CPU builds the next). With overlap, each window has two colour buffers in turn.
  - The swap presents the frame *before*, which the GPU finished while the program drew this one, and only then submits this frame's jobs.
  - The GPU draws this frame while the program makes the next. The swap waits only for the copy of a finished frame, which is still stored before the swap returns, so the Wimp never draws under an unfinished copy.
  - The cost is a frame of latency on screen and a second colour buffer.
  - EGL allows it only when the whole frame is shown: no damage rectangles or partial update, buffer age not asked, not `EGL_BUFFER_PRESERVED`. Redraws and read-backs use the newest finished frame.
  - GPU library interface version 9 (`end_frame_shown`, `swap_end`; `r3d_end_frame_shown`, `r3d_swap_end` in libOSMesa's RISC3D switch).
  - On the owner's Pi 4, `presenttest -w 1024 768 -g 12 -nf -i 0` (little CPU work a frame, so little to overlap): 137.5 to 140.6 fps, and 118 to 134 with a menu open; all its checks pass, 4 runs of 4. (The first try left the area a closed menu uncovered black in half the runs: the state tracker was told of the new colour buffer by its stamp only, which it reads only when the framebuffer state is marked changed, so Mesa went on drawing into one buffer. Now it's marked, as Linux's DRI frontend does.)
  - EGL host harness: 656 checks.
  - **With our own scaling blit** (`V3DM$NoScale`, or a V3DRender before 0.38), the blit's job alone is submitted before the present, and this frame's after it, as without the blit. Before, everything was submitted first, so the overlap was lost (0 A.D. at 75%: 15 fps, against 24 with V3DRender's scaled present). `presenttest -w 1024 768 -r 768 576 -g 12 -nf -i 0` with `V3DM$NoScale 1`: 136 to 145 fps, all checks passing.
  - **Mesa's buffer cache keeps up to 128 MB** (48 MB before; `*Set V3DM$BOCache <MB>`, 8 to 512). With overlap, two frames' buffers are in use at once, and 0 A.D. full screen overflowed the cache, making and closing about 480 buffers a second (V3DRender's report), where without overlap it made none. A buffer the GPU module refuses still empties the cache first.
- **SDL with vsync in a window: the swap waits less.** SDL waited for the vsync in `Wimp_PollIdle` a centisecond at a time until EGL said it wouldn't wait, which often overshot the vsync, so the swap then waited for the next one. 0 A.D.'s swap took 37-40 ms with vsync on (26 fps without, 15 with). Now SDL asks EGL how long the wait is (`EGL_SWAP_WAIT_US_RISCOS`, new, `eglQuerySurface`), polls the Wimp for the whole centiseconds of it, leaving at least 2 ms, and lets EGL wait the rest.
- **SDL: a full-window full screen (`SDL_WINDOW_FULLSCREEN_DESKTOP`) is the whole screen.** The Wimp kept the borderless window's 1-pixel outline on the screen, so its visible area was 2 pixels short each way (1918x1198 on a 1920x1200 screen), and the frame went through the scaled present. The window may now go off the screen (window flag bit 6). On the owner's Pi 4, 0 A.D.'s full screen is now presented unscaled.
- **SDL: every GL frame in a window is shown.** SDL's driver gave a window's EGL surface swap interval 1 whatever the program set, and held a frame that would have to wait for the vsync, to show it from the event loop. With V3DRender's present (20.3.5-24) that wait applies to every window, so a held frame was often replaced by the next swap before the event loop showed it. 0 A.D. at interval 0 showed about a third of its frames, at interval 1 about 70%, and spent 10-16 ms of each frame in the event loop showing held ones. Now, in a window not on an overlay:
  - at interval 0 the EGL surface's interval is 0, and every frame is shown at once (it may tear, as the program asked);
  - with vsync, the swap waits (mostly in `Wimp_PollIdle`, then up to the vsync) and shows every frame.

  Only frames through a hardware overlay are still held for a buffer switch. SDL host harness: all checks pass.
- **SDL windows are presented unscaled.** SDL always gives its window surfaces a render size, the window's own, and EGL took any render size as a scaled window. So every SDL GL window went through V3DRender's scaled present, which costs a GPU render job a frame, rather than its plain copy. A render size the same as the visible area is now shown as it is. Found from 0 A.D.'s `V3DM$Stats`: one more render job for each frame shown.
- **`*Set EGL$Stats 1`:** every 5 seconds, a line on stderr of what window swaps did. It counts `eglSwapBuffers` calls, window swaps, window updates and their rectangles (and those in Wimp redraws), frames the GPU showed or refused, and rectangles plotted. A program can compare its own frame count with what reached the screen (0 A.D.).
- **On the GPU, a frame's binner gets up to 4 MB of tile memory to start with, not 512 KB** (`v3d/patches`: `broadcom/common/v3d_util.c`). Each time the binner outgrows it, V3DRender has to give it more from a pool of its own. A frame that outran the pool stalled until the job timed out and the GPU was reset. 0 A.D. at 1024x768 overflowed about 2.5 times a frame, with a reset every 4 to 5 seconds. Freed tile memory goes back to Mesa's buffer cache, so the larger blocks cost memory, not time. `*Set V3DM$TileAlloc <KB>` changes the most (64 to 65536; 512 is Mesa's own).
- **EGL: `EGL_PRESENT_RISCOS`** (`eglQuerySurface`, new) says whether a window's frames are shown by the GPU itself (V3DRender's present). With `EGL_OVERLAY_RISCOS`, a program can tell all three apart: overlay, GPU present, CPU plot. ClassiCube asked, to show it in its title bar. `EGL$OverlayStatus` now says "presented by the GPU" for such windows; it used to keep an out-of-date "plotted" (0 A.D.).
- **On the GPU, OSMesa contexts drew into one pixel when the program never called `glViewport`.** 20.3.5-24 fixed this for EGL surfaces only (libOSMesa's RISC3D switch, `r3d_surface`). A context made current with `OSMesaMakeCurrent`, or drawing into the program's memory (`r3d_draw_into`), kept the 1x1 viewport Mesa gave it before it had a buffer. The first buffer now sets the viewport and scissor box to fit, in all three cases. Found by the new `streamtest`'s checks: on the owner's Pi 4 all four failed with 20.3.5-24 (the whole texture drawn into the corner pixel) and pass with the fix.
- **Texture uploads and indexed draws from the program's memory cost the GPU library's CPU less** (`v3d/patches`). Measured with a new test, `streamtest`: 8 uploads a frame of a 256x256 texture, 64 `glDrawElements` a frame from client arrays, and `glReadPixels`, with a check of each upload format.
  - **8-bit swizzles with NEON**, 16 pixels at a time (`main/format_utils.c`). This covers GL_RGB data padded to RGBX, BGR(A) to RGBA, and luminance. The C loop cost about 18 instructions a pixel for RGB, nearly three quarters of a GL_RGB upload. The result is bit for bit the C loop's, except an X channel, which the C loop leaves undefined.
  - **The lowest and highest index of a draw with NEON** (`vbo/vbo_minmax_index.c`), 8 or 16 indices at a time. Mesa has an SSE4.1 version only; the C loop cost about 7 instructions an index.
  - **Textures tiled a row of utiles at a time** (`broadcom/common/v3d_tiling.c`). In the GPU's UIF layout each 4x4 utile's address was worked out by a call through a function pointer, about 60 instructions, more than the NEON copy of the utile. The addresses are the same: checked against Mesa's own code over 20,000 random boxes, loads and stores, at every pixel size.
  - The NEON code is checked against the C over 260,000 random cases under qemu-arm. The GPU library runs only on a Pi 4, which always has NEON.
  - On the owner's Pi 4, CPU time per 256x256 upload: RGBA 0.48 ms to 0.23, RGB 0.76 to 0.29, BGRA 0.48 to 0.23, luminance 0.20 to 0.13. `glReadPixels` in BGRA: 1.67 ms to 1.13. Indexed draws from client arrays: 8% less (most of the rest is copying the vertices).
- New test `streamtest` (in the tests zip).

## 20.3.5-24: windows shown by the GPU, half the CPU a draw call, and UnixLib 5.0.3.12

Natively on a Pi 4, a window the GPU draws is now shown by the GPU too (V3DRender's present), under menus and other windows, scaled by it when the window has a render size: a 640x400 window at 565 fps where the plot gave 66. Draw calls that change state cost the CPU half as much or less; the GPU starts on a frame while the swap waits for the vsync, and no longer stores depth and stencil at the end of it. EGL gains 16-bit (5:6:5) configs, in software and on the GPU. A buffer the GPU refuses is `GL_OUT_OF_MEMORY` rather than a crash, and SDL's mouse look, 16 bpp desktops and video restart are fixed. Built with riscos-crossdev 1.14 (UnixLib 5.0.3.12).

What you need: RISC3D module 0.05 or later, as before. For windows shown by the GPU, V3DRender 0.31 or later (0.32 for C64K desktops, 0.37 for its one-pass present, 0.38 for scaled windows); with an older one, windows are plotted as before. Developers: relink with the new devkit, using riscos-crossdev 1.14 or UnixLib 5.0.3.12.


- **Built with riscos-crossdev 1.14, whose toolchain has UnixLib 5.0.3.12** (`.riscos-deps`; before, 1.11's toolchain with 5.0.3.12's `libunixlib.a` and 5.0.3.11's new `pthread.h`, `stdlib.h` and `unistd.h` put in it by hand). 1.14 also brings 5.0.3.12's start-up `crt0.o`, whose data is now word aligned (1.11's wasn't; it happened to land aligned in our programs, which all passed `check-data-align.py`, and still do). The libraries are the same code as before.
- **UnixLib 5.0.3.12** (riscos-unixlib; 5.0.3.12 word-aligns UnixLib's own data, which 5.0.3.10 and 5.0.3.11 left to the link: a program could abort before `main` on a Pi). The test programs, examples and ports link it, so they no longer die now and then at start-up with "ARMEABISupport could not handle an abort" (its M3), and `__thread` variables are one per thread (its P12; the GPU library's few are per-thread scratch, so this is what it expects). The shared libraries in !MesaLibs don't contain UnixLib: a mixed program takes its own.
  - **Against 5.0.3.10 on the owner's Pi 4** (the same programs linked with each, run twice in turn; the two runs of each agreed to 1%): the GPU library's CPU per draw call is 6-40% lower where state changes (blend on/off 1.90 to 1.54 us, `glBindTexture` 4.30 to 3.92, `glUseProgram` 8.32 to 7.38, immediate mode 0.58 to 0.35), and the same with nothing between draws; start-up the same. Software glbench is 1-4% slower (tex 9.96 to 10.10 ms, blend 10.10 to 10.50, glsl 12.54 to 12.79), and GPU glbench about 2% (its read back), most likely 5.0.3.11's page-touch before each long `memcpy` (M3): not yet isolated.
  - **The GPU library's 9-byte flags section is word aligned** (`tools/elf-align-data.py` on its `ld -r` object), so it passes riscos-crossdev's `check-data-align.py` as the other libraries and all the test programs do.
  - **SDL doesn't call `sysconf` for the processor count or memory size** (`patches/sdl2`: `src.cpuinfo.SDL_cpuinfo.c.p`). The new `unistd.h` defines `_SC_NPROCESSORS_ONLN` and `_SC_PHYS_PAGES`, so SDL would have started asking, and the shared libSDL2 would then have needed `sysconf` from mixed programs linked before, which don't give it (`build/build-shared.sh` checks for exactly this). The answers stay as before.
- **Scaled windows scaled by V3DRender 0.38's present itself** (`DRM_RISCOS_PRESENT_SCALE`, bilinear with `LINEAR`), in place of the GPU library's own blit into a second buffer: one pass, and no second full-size buffer. Asked once (a test with `SCALE`, which 0.31-0.37 refuse); with an older V3DRender, or a frame it won't take scaled, the blit as before (`*Set V3DM$NoScale 1` for the blit, to compare). On the owner's Pi 4, `presenttest`, all checks passing:

  | Window | 0.38 scaling | Our blit |
  |---|---|---|
  | 1600x1000 from 800x500 (nearest) | 240 fps (207 with a menu open) | 148 fps (122) |
  | 1600x1000 from 1024x640 (bilinear) | 204 fps (186) | 144 fps (117) |
  | 640x400 from 320x200 | 1125 fps | |
  | 1600x1000 from 800x500, 5:6:5 frame | 254 fps | |

  The same in a C64K desktop: 211-257 fps at 1600x1000, 32-bit and 5:6:5 frames, nearest and bilinear, all checks passing. The present's request is now 56 bytes when scaling (`DRM_IOCTL_RISCOS_PRESENT_SCALED`); unscaled presents keep the 48-byte request every V3DRender from 0.31 takes.
- **On the GPU, half or less of the CPU time per draw call when state changes** (a texture bound, a program used, blending turned on or off). Found with a new test, `drawtest` (microseconds of CPU per draw, in seven kinds), and a profile of the GPU library itself under qemu-arm (`tests/host-harness/mesa/arm/prof-gpu.sh`: the RISC OS build linked into an ARM Linux program with a fake GPU, then `tools/hotfuncs.py` over qemu's hotblocks plugin). In Mesa 26's v3d driver (`v3d/patches`):
  - the table of compiled shader variants hashed each lookup's key with BLAKE3, whose portable C (there's no ARM32 SIMD version) was half the CPU time of such draws: it now uses Mesa's ordinary hash (the table still compares whole keys);
  - the last eight variants found for each stage are kept by key, so most draws skip the table altogether;
  - a job's buffers are kept in a small table by address, before its hash set.

  On the owner's Pi 4 (microseconds of CPU a draw, 500 draws a frame):

  | Between draws | Before | After |
  |---|---|---|
  | nothing | 0.71 | 0.63 |
  | `glUniform4f` | 2.78 | 2.15 |
  | `glBindTexture` | 8.06 | 3.69 |
  | `glEnable`/`glDisable(GL_BLEND)` | 4.91 | 1.66 |
  | `glUseProgram` | 15.52 | 7.59 |
  | client-side arrays | 2.33 | 1.68 |

- **GPU programs start quicker:** libOSMesa's GPU switch asked Mesa 20's dispatch for each slot's name with a search of the whole table each time, a fifth of the instructions before the first frame. It now gets them all in one pass (`patches/mesa`: riscos-proc-names).
- **Software Mesa: a fragment program's colours are converted to 8 bits with NEON** (`patches/mesa`: riscos-convert-neon), bit for bit the same (checked against the C over 616 million values, and by the ARM rendering checks). glbench's glsl scene on the owner's Pi 4: 12.8 ms a frame, against 13.2.
- **No 64-byte or larger store is the first touch of a page in riscos-mesa's own code.** ARMEABISupport maps a stack page (and an mmap'd page given back with `madvise`, which nothing here does) when it is first touched, and completes at most 60 bytes of the access that touched it; a longer one killed the program ("ARMEABISupport could not handle an abort"). UnixLib 5.0.3.11-rc8 fixes memcpy and setjmp, which is what killed `presenttest` about 1 run in 8; with it, 30 of 30 runs passed on the owner's Pi 4. riscos-mesa's own two such stores now load a byte from each page first: the GLSL JIT's `vpush {d8-d15}` (`patches/mesa`: riscos-glsl-jit) and the GPU library's 128-byte copy out of the GPU's buffers. A function GCC compiles with a 64-byte `vpush` can still meet it: that needs ARMEABISupport to complete longer accesses.
- **On the GPU, a program that never calls `glViewport` drew into one pixel.** Mesa sets a context's viewport and scissor box when it is first made current, and the GPU library's contexts were first made current at 1x1, before EGL gave them their surface's size. The first surface now sets them to fit, as RISC3D's command stream client already did (libOSMesa's RISC3D switch, `r3d_surface`). Found with `presenttest -g`: 40 layers of blended quads drew nothing, and with the fix they cover the window (owner's Pi 4).
- **The GPU starts on a frame while the swap waits for the vsync.** `eglSwapBuffers` submits the frame's jobs before its vsync wait (as part of ending the frame, below), rather than when the frame is shown after it. `*Set V3DM$LateFlush 1` restores the old order, to compare. On the owner's Pi 4, a 1600x1000 window with about 12 ms of GPU drawing a frame at swap interval 1: 54.6 fps, against 35.2 fps the old way (`presenttest -g 12 -nf`).
- **RISC3D client 0.13** (was 0.12), inside libOSMesa: `*Set RISC3D$Disable` now turns RISC3D off as documented. 0.12 read the variable with a test that never saw it set (found by the riscos-dhewm3 port).
- **Scaled windows shown by the GPU too.** A window surface with a render size (`EGL_RENDER_WIDTH/HEIGHT_RISCOS`, as SDL's scaled windows use) or a window scale above 1, filling its visible area, was still drawn into its sprite and plotted by `OS_SpriteOp` scaled, on the CPU. Now the GPU scales the frame to the visible area's size (a blit into a second tiled buffer: nearest for whole multiples, else bilinear) and V3DRender's present shows that, under menus and other windows as before. A resized window is scaled to its new size; damage rectangles are stretched as for the plot. GPU library interface version 8 (`present_scaled`; `r3d_present_scaled` in libOSMesa's RISC3D switch); with an older library a scaled surface is plotted as before. Work-area surfaces (`EGL_WINDOW_SCALE_RISCOS` on a fixed surface) are still plotted. `presenttest -r W H` tests it.
  - **On the owner's Pi 4** (V3DRender 0.35, swap interval 0, all checks passing: whole window filled, menu on top, redrawn after): a 640x400 window from 320x200 at 548 fps, from 512x320 (bilinear) at 525 fps; a 1600x1000 window from 800x500 at 99 fps. With a menu open the GPU keeps 420 fps at 640x400 where the CPU's scaled plot drops to 197 (320x200) and 101 (512x320). At 1600x1000 with no menu, the CPU's scaled plot is still quicker (141 fps): the GPU's scale and present cost about 7 ms of GPU time a frame there, while the swap waits. Swap interval 1: 56-59 fps.
  - **With V3DRender 0.37** (one-pass present of a tiled frame), on the same Pi: a 1600x1000 window at 251 fps (0.35: 149; the CPU's plot 107-176), 218 fps with a menu open; from 800x500 at 130 fps (0.35: 99; the CPU's scaled plot 124-141); a window partly off the screen's left and top edges at 174 fps, all checks passing.
- **The GPU no longer stores depth and stencil at the end of each frame.** They are undefined after `eglSwapBuffers` (EGL 1.4, section 3.9.3), so the swap tells Mesa (`invalidate_resource`, as Linux's DRI frontend does) and the frame's last job doesn't write them out. On the owner's Pi 4, a 1600x1000 window with a 24-bit depth buffer, drawn without `glFinish` before the swap: 132.5 fps, against 105.9 with them stored (`*Set V3DM$KeepDepth 1`, to compare). A program that calls `glFinish` before swapping stores them anyway. GPU library interface version 8 (`end_frame`; `r3d_end_frame`). Host harness: 652 checks.
- **SDL: windows drawn at the right size in alpha desktop modes** (`C16M LABGR`, Configure's RISC3D "z-layer complex overlays" before RISC3D 0.22, or `framebuffer_ignore_alpha=0`). In those modes `OS_SpriteOp 15` makes the window's sprite with RISC OS 5's mode word with flags (type 15: the eigen factors in bits 4-7, ModeFlags in bits 8-15). SDL read it as an old-style mode word's dpi, so the picture was plotted at half width, with the window's right half never drawn: ClassiCube's launcher, found by RISC3D. `RISCOS_SpriteEigs` reads both forms. Checked on the owner's Pi 4 through TestAgent in `X1920 Y1200 C16M LABGR F60`: before, a 400x200 test window was drawn in its left half only; after, the whole window.
- **EGL: 16-bit (5:6:5) configs**, for software and the GPU. Four new configs (the depth/stencil choices) with red 5, green 6, blue 5, no alpha: red in bits 0-4, as RISC OS's 5:6:5 (sprite type 10, a C64K mode). `EGL_NATIVE_VISUAL_ID` 0x0080 (`EGL_RISCOS_VISUAL_565`), `EGL_MATCH_FORMAT_KHR` `EGL_FORMAT_RGB_565_KHR`.
  - **Which comes first:** in a 16 bpp desktop the 5:6:5 configs sort first, unless a program asks for more than 5/6/5 bits, so a program that asks for 5/6/5 and takes the first config (as Pi programs do) gets 16 bits. In a 32 bpp desktop the 8-bit ones stay first.
  - **In software** OSMesa draws 5:6:5 (`patches/mesa`: riscos-osmesa-565, a new `OSMESA_RGB_565_RISCOS` format) into a 16 bpp sprite, plotted pixel for pixel in a 5:6:5 desktop and converted (OS_SpriteOp 52) elsewhere. Full screen draws straight into a 5:6:5 screen's memory (or its banks). Pbuffers, pixmap surfaces on type 10 sprites and `eglCopyBuffers` between 16 and 32 bits work too (host-tested); `EGL_KHR_lock_surface` reports the 16-bit pixel layout (not yet tested). Hardware overlays and EGL images from sprites stay 32-bit.
  - **On the GPU** the context's colour buffer is RGB565 (GPU library interface version 7, `create_format`; `r3d_create_format` in libOSMesa's RISC3D switch), half the memory and bandwidth, shown by V3DRender's present (0.32: its RGB565 source) or read back.
  - **On the owner's Pi 4** (`presenttest -16`, a 640x400 window, swap interval 0, all checks passing: menu on top, colours by `OS_ReadPoint`):

    | Desktop | GPU, 5:6:5 | Software, 5:6:5 | Software, 8888 |
    |---|---|---|---|
    | C64K | 626 fps | 812 fps | 422 fps |
    | C16M | 580 fps | 516 fps | |

    The GPU context reported 5/6/5 colour bits.
  - A context and surface must both be 16-bit or both 32-bit (`EGL_BAD_MATCH` otherwise). Host harness: 640 checks (its fake RISC OS now has type 10 sprites and a real 5:6:5 screen).
- eglChooseConfig could write past its list once there were more than 8 configs: the list is now sized from the configs.
- **Windows shown by the GPU (V3DRender 0.31), under menus and other windows.** Natively on a Pi 4, an EGL window surface drawn by the GPU library is now drawn in the GPU's own tiles, and V3DRender 0.31's `DRM_IOCTL_RISCOS_PRESENT` copies each finished frame into the window's visible rectangles, as the Wimp gives them in its update and redraw loops. To the Wimp it's an ordinary redraw, so menus, other windows and drags stay over the picture, with no overlay, mode change or config.txt line. The copy is waited for before the swap returns, before the Wimp can draw anything else there.
  - **Speed:** on the owner's Pi 4, a 640x400 window cleared and swapped ran at 565 frames a second, against 66 with the plot. Drawing into tiles took 0.5 ms a frame where drawing into the sprite's rows took 13 ms; the copy itself is about 0.9 ms with the swap.
  - **glCopyTexSubImage2D from the window stays on the GPU** (David Sharp's Doom 3 item), as the window is an ordinary tiled colour buffer now.
  - **Checked on the Pi in 16M colours, C32K (1:5:5:5), C64K (5:6:5) and both in LTRGB order:** a menu opened over the window stayed on top while it drew; the window was redrawn under it when it closed (`OS_ReadPoint`). C64K needs V3DRender 0.32 (0.31 swapped red and blue there).
  - Either surface layout (TBGR or TRGB) is presented: the GPU's frame is the same, and V3DRender stores it in the screen's order.
  - **The plot is kept for:** older V3DRender (the ioctl isn't there: `-ENOTTY`), RISC OS on Linux (no DRM device: the GPU library isn't used there at all), screens V3DRender won't take, work-area surfaces (scaled ones too, until the entry above), lockable surfaces, hardware overlays, and `*Set EGL$Present 0`. A refused present is plotted (read back) that frame; `-EBUSY` only that frame, others until the screen mode changes.
  - GPU library interface version 5 (`draw_tiled`, `present`); `r3d_draw_tiled` / `r3d_present` in libOSMesa's RISC3D switch. New test `presenttest` (layering and timing; with `EGL$Present 0` for the plot). Host harness: 616 checks.
- **Windows no longer tear: the swap waits at most one vsync** (swap interval 1 or more), so the copy or plot starts just after it, as through a hardware overlay. `eglSwapWouldWaitRISCOS` now answers for windows too, so SDL's driver waits in `Wimp_PollIdle` and the blocking part is at most 3 ms. Swap interval 0 never waits. `docs/DECISIONS.md` changed to say so.
- **On the GPU, extension functions reach the GPU** (David Sharp: GL_EXT_stencil_two_side's faces wrong on the Pi 4). The GPU library's list of gl functions had only the 1,300 with Mesa 26 entry points by name; extension-only ones (`glActiveStencilFaceEXT`, `glStencilOpSeparateATI`, `glStencilFuncSeparateATI` and others) were missing, so a GPU context's call went to the software renderer's function and did nothing there. libOSMesa now asks the GPU library (interface version 6, `get_proc`) for every name Mesa 20.3.5's dispatch has that its list lacks.
- **Software Mesa: two-sided stencil drew no quads** (David Sharp's d3gltest: shadow volumes, and every draw after them, wrote nothing in software). With two-sided stencil, swrast's setup drew a quad only if the vertex buffer had edge flags, which it has only in line and point polygon modes; it now draws the quad's two triangles (`patches/mesa`: riscos-two-sided-stencil). The draws after it were dropped too, as the same path stayed chosen: this is very likely David's item 5 (immediate mode writing nothing after a VBO and ARB-program draw), whose next draw is a two-sided stencil quad.
  - New test `stenciltest` (and host check `render-stencil2`): each column's stencil value through all three APIs, so swapped faces show too. On the owner's Pi 4: 3 of 3 on the GPU and in software (before: software 0 of 3).
- **A buffer the GPU refuses is GL_OUT_OF_MEMORY, not a crash** (David Sharp: Quake 3, Doom 3 and Mupen64Plus died in `v3d_bo_map` or in a `memcpy` to address 0 when V3DRender's area was clamped to 128 MB). Mesa's v3d driver maps and uses the buffers it asks for (command lists, tile state, uploads) without checking. On RISC OS (`v3d/patches`: `v3d_bufmgr.c`, `v3d_job.c`, `v3dx_draw.c`):
  - a refused `DRM_IOCTL_V3D_CREATE_BO` is tried again for up to 50 ms, as jobs ending give memory back;
  - then a stand-in in ordinary memory is given instead of NULL, so nothing crashes, and a job naming one isn't submitted;
  - `glGetError` says `GL_OUT_OF_MEMORY`, so the program can say so, and Mesa logs the first refusal with its size.
  - **Checked on the owner's Pi 4** with the new `oomtest` and `*Set V3DM$Refuse 60` (a new test switch: the GPU library refuses every new buffer after that many): GL_OUT_OF_MEMORY at the 48th 1 MB texture, and 50 more frames drawn after it with no crash.
- **SDL: relative mouse mode (mouse look) fixed three ways** (David Sharp's reports and his riscos-quake3 patches 06-08, done here on riscos-mesa's driver rather than as his patches, which build on two others):
  - **The same speed at any render size or window scale:** movement is reported in screen pixels, as other systems report a mouse's own movement, not scaled to the window's pixels (a 300-line render size full screen turned the view at under half speed). Half pixels are carried over.
  - **No drift with the mouse still:** the pointer is held on a whole screen pixel, where OS_Word 21 really puts it. The window's middle often fell between two, and every poll read the half pixel as a move (dhewm3: one pixel down every poll). One function gives the centre for both placing and reading, so they can't disagree.
  - **No jump when it starts:** where the pointer is when relative mode starts, when the window gets the input focus back, or after a screen mode change, isn't a move (it turned the view at the start of play).
  - sdl-wimp host harness: 94 checks; its fake pointer now lands on whole pixels as RISC OS's does.
- **SDL and EGL draw correctly in 16 bpp (and other non-32 bpp) desktops** (David Sharp). `OS_SpriteOp 34` copies a sprite's pixels as they are, so a 32 bpp window sprite plotted into a 16 bpp screen came out as the wrong shape and colours. SDL's window plot now uses `OS_SpriteOp 34` only when the sprite matches the screen's depth and scale, and `OS_SpriteOp 52` (scaled, no translation table: RISC OS converts the pixels) otherwise; EGL's window plot does the same. Checked on the owner's Pi 4 through TestAgent in a 64K-colour mode: the geometry and the pixels (read back with `OS_ReadPoint`) are right on both paths.
- **SDL: quitting SDL's video and starting it again keeps the GPU** (David Sharp). `SDL_QuitSubSystem(SDL_INIT_VIDEO)` called `Wimp_CloseDown`, and RISC3D closes a task's contexts then, so a program that restarts video (to change mode, say) got Mesa's software renderer on its second start (`st_api_create_context failed`). When the program has drawn through RISC3D, SDL now removes its icon bar icon but keeps its Wimp task, and reuses it on the next start. Checked on the owner's Pi 4: V3D after the restart, and nothing left in RISC3D after the program ends, also when it quits video before exit.
- **SDL: desktop modes set by number** (David Sharp). `OS_ScreenMode 1` gives a mode number (below 256) instead of a selector pointer when the mode was set by number; SDL now builds a selector from the mode's variables then. Not yet checked with a numbered mode: the owner's Pi 4 won't take one; selector modes work as before.

## 20.3.5-23: shared contexts and threads on the GPU, and the GPU drawing into a program's own memory

For programs that draw on the GPU from several threads, and for RISC3D's setup window. Natively on a Pi 4, the GPU library's contexts can share objects and be current in several threads at once. A new EGL extension, `EGL_RISCOS_image_memory`, lets the GPU draw straight into memory the program has, with nothing read back. EGL gains the surfaceless platform. !MesaLibs gains GPUProbe, which reports what the GPU gives with no program running. The GPU library closes its GPU file at exit, refuses memory with no pages behind it, and makes fewer new buffers.

What you need: RISC3D module 0.05 or later, as for 20.3.5-22. For `EGL_RISCOS_image_memory`, V3DRender 0.23 or later, which follows pages RISC OS moves (0.25 adds a page pool). For shared contexts under RISC OS on Linux, RISC3D and Linux3D 0.06 and rol-3d 0.20 (riscos-risc3d 0.23-1).

- **The GPU library makes fewer new buffers** (a profile on the Pi of a program that makes and drops many textures and render targets: `DRM_IOCTL_V3D_CREATE_BO` was the GPU library's largest item, ~5% of its time). Natively a new BO is dear: V3DRender claims its pages from RISC OS one by one and clears them uncached. On RISC OS, Mesa's BO cache (`v3d_bufmgr.c`) now:
  - keeps freed BOs 8 s instead of 2, up to 48 MB, the oldest going first;
  - meets a request from a BO up to a quarter bigger, trying the oldest BO in up to 4 buckets.
  - `V3DM$Stats` adds a line, `buffers: N from Mesa's cache (KB), M made new (KB)`.
  - V3DRender 0.25 adds a pool of freed pages behind it (a new BO without claiming pages from RISC OS), and confirmed that a BO closed while a job still uses it keeps its pages until the job is done.
  - Under QEMU with `V3DM$Fake` (whose busy checks now say busy one time in four), glbench gets about 3 of 4 buffers from the cache; `gpu-image` 19 of 19.

- **The GPU library refuses memory with no pages behind it** instead of giving the GPU page 0. Before memory is imported (window surfaces, `EGL_RISCOS_image_memory`), each of its pages is looked up (`OS_Memory 0`). A page with none behind it is read once, so that an area which puts pages in when they are first touched (ARMEABISupport's, as behind UnixLib's shared memory) does so, and looked up again. If it still has none, the import is refused: `eglCreateImageKHR` gives `EGL_BAD_ALLOC`, `V3DM$Trace` names the page, and a window surface is read back as before. GPU hangs, MMU errors at page 0 and lost tiles seen on the Pi had this as one cause. The other was pages RISC OS moved after the import, which V3DRender 0.23 follows.
- **GPUProbe no longer crashes when a UnixLib program starts it** (RISC3D's setup window: about one run in four, in `driParseConfigFiles`). Mesa 26's driconf matched each context's program against its table of Linux applications and engines with UnixLib's `regcomp`/`regexec`, and died in `regexec`. RISC OS programs are none of those, so on RISC OS the matching is skipped (`v3d/patches`: `src/util/xmlconfig.c`).
- **GPUProbe no longer leaves a RISC3D context per run.** This is the change below, closing the GPU file at exit.

- **EGL: `EGL_RISCOS_image_memory`, the GPU drawing straight into the program's own memory** (for programs that draw each frame into a renderbuffer and `glReadPixels` it into a shared memory buffer, which made them slower on the GPU than in software):
  - `eglCreateImageKHR(dpy, EGL_NO_CONTEXT, EGL_MEMORY_RISCOS, pixels, attribs)` makes an EGLImage over page-aligned memory the program has (`EGL_WIDTH`, `EGL_HEIGHT`, `EGL_ROW_BYTES_RISCOS`, `EGL_LINUX_DRM_FOURCC_EXT`: ARGB8888 (B,G,R,A bytes, cairo's ARGB32; the default), XRGB8888, ABGR8888 (R,G,B,A) or XBGR8888). `glEGLImageTargetRenderbufferStorageOES` makes it a renderbuffer, so a framebuffer object draws into it with no copy; `glEGLImageTargetTexture2DOES` makes it a texture. Row 0 of the memory is GL's bottom row. After `glFinish`, or a fence waited for, the frame is in the memory.
  - Listed only where the GPU library draws (natively, RISC3D with V3DRender); elsewhere the extension is absent and programs read back as before. Tokens in `EGL/eglext_riscos.h` (`EGL_MEMORY_RISCOS` 0x3FFB, `EGL_ROW_BYTES_RISCOS` 0x3FFC).
  - The GPU library maps the memory into the GPU (`DRM_IOCTL_RISCOS_IMPORT_MEMORY`, as for window surfaces) and gives Mesa the image through its frontend (`get_egl_image`); `riscos_mesa_gpu` interface version 4 (`image_create`, `image_destroy`, `image_target`); `r3d_can_image` / `r3d_image_create` / `r3d_image_destroy` / `r3d_image_target` in libOSMesa's RISC3D switch.
  - New test `gpu-image` (tests-mixed, `mx-gpu-image`): both byte orders, row order, glReadPixels agreeing, the image as a texture, a fence, the errors, and the time for a 1024x768 frame drawn into memory against drawn and read back. Under QEMU (RISC OS on Linux) with `V3DM$Fake`: 19 of 19 (nothing is drawn there, so the pictures aren't checked); without it the extension isn't listed, as it shouldn't be there. `gpu-share` still 14 of 14. Host harness: 595 checks. On the owner's Pi 4 natively, a program drawing through it worked with V3DRender 0.23. `gpu-image` itself hasn't been run on a Pi.
- **The GPU library closes its GPU file when the program exits** (`exit()` or returning from `main`), so its GPU memory and RISC3D's record of it go then. Programs that aren't Wimp tasks (helper processes, commands) left them behind: RISC3D listed them under task 0 until a restart. A program that crashes still does.

- **!MesaLibs.GPUProbe** (`shared/gpuprobe.c`, linked mixed into `!MesaLibs.bin`): what the GPU gives programs here, with no other program running, for RISC3D's setup window. For OpenGL, OpenGL ES (its highest) and OpenGL ES 1.1, "key: value" lines: the route (RISC3D, software or none), GL_VERSION, GL_RENDERER, the shading language, the largest texture and the extensions (format 1, in !Help). On the owner's Pi 4 natively: OpenGL 2.1, OpenGL ES 3.1 and ES-CM 1.1, Mesa 26.1.6 on V3D 4.2.14.0, GLSL 1.20 / ES 3.10, largest texture 4096.

- **The GPU library: shared contexts, and a context per thread** (for programs that paint in one thread and composite in another, every context sharing the compositor's objects):
  - `eglCreateContext` sharing a GPU-library context gives another GPU-library context sharing its objects (textures, buffers, renderbuffers, framebuffers, programs): `riscos_mesa_gpu` interface version 3 (`create_shared`), `r3d_create_shared` / `r3d_can_share` in libOSMesa's RISC3D switch, Mesa's own sharing. With RISC3D's command stream (RISC OS on Linux) it is still `EGL_BAD_MATCH`; sharing with an OSMesa context still gives an OSMesa one, and never an OSMesa context when the sharer is on the GPU.
  - Contexts can be current in several threads at once. Mesa 26's glapi keeps the current dispatch and context per thread as well as in the globals one thread reads directly, and switches to the per-thread ones when a second thread makes a context current (single-threaded programs cost nothing more). The RISC3D switch's current context and its read-back buffer are per thread / per context. Destroying a context no longer unbinds another one current in the same thread.
  - **Under RISC OS on Linux too: RISC3D client 0.12** (was 0.11), inside libOSMesa: `r3d_create_shared` / `r3d_can_share` for the command stream (with RISC3D and Linux3D 0.06 and rol-3d 0.20; older ones can't, and a context sharing a RISC3D one is `EGL_BAD_MATCH` as before) and a current context per thread. EGL's note of RISC3D's current context (for display planes) is now the calling thread's.
  - **On the owner's Pi 4 natively (V3DRender 0.19, RISC3D 0.08), through TestAgent:** `gpu-share` 15 of 15, the two threads interleaved and the shared framebuffer's picture right; egltest on the GPU 42 of 43 (the one is "sprite changed", as always on the GPU).
  - New test `gpu-share` (tests-mixed, `mx-gpu-share`): under QEMU with `V3DM$Fake`, 14 checks pass with the two threads interleaved (and the same program in software); host harness 584 checks.

- **EGL: `EGL_MESA_platform_surfaceless`.** `eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL)` gives the display, for programs that draw only into framebuffer objects (made current with no surface: `EGL_KHR_surfaceless_context`). Host harness: 582 checks.

## 20.3.5-22: RISC3D's allocated SWIs

RISC OS Allocations gave RISC3D its own SWI chunk, &5AF80 (it used the provisional &C3D00), and RISC3D 0.05 answers only the new numbers. This release talks to it there: with RISC3D 0.05 or later programs draw on the GPU again; an older !MesaLibs or a program linked against 20.3.5-21 or earlier finds no RISC3D 0.05 and draws in software.

- **RISC3D client 0.11** (was 0.9), inside libOSMesa: only `r3d.h`'s five SWI numbers changed (RISC3D_Info &5AF80, _Register &5AF81, _Open &5AF82, _Close &5AF83, _Sync &5AF84).
- **The GPU library's libdrm layer** (`v3d/libdrm/src/drm_riscos.c`) uses the same numbers for RISC3D_Info, _Open and _Close. V3DRender's own SWIs (its allocated chunk &5AFC0 from 0.16) are never named: its ioctl SWI comes from RISC3D_Info's r5, as before.
- **Docs:** RISC3D module 0.05 or later; a program that must have it uses `RMEnsure RISC3D 0.05 Error This program needs !RISC3D`.
- **Host tests:** the RISC3D end-to-end run uses RISC3D's own host stand-in for RISC3D_Info (RISC3D source at v0.11): 28 EGL and 23 OSMesa checks pass.

- **Docs for the GPU library:** the README has a section on the GPU (RISC3D decides; `libMesaGPU` on a native Pi 4; what each machine gets), the shared libraries and !MesaLibs, the new downloads, build steps and licences. `v3d/README.md` now describes the released GPU library rather than the prototype. `docs/DECISIONS.md` explains the two Mesas, the porting guides' README and the devkit's docs index say how a port gets the GPU, and the EGL guide and `egl/README.md` are up to date (natively, OpenGL stays at 2.1 on the GPU; windows are drawn into their own memory).
- **`docs/ALLOCATIONS.md`:** the RISC OS names reserved for riscos-mesa (RISC OS Open, 7 and 18 November 2026) and the two still to request, `V3DM$Why` and `DispmanX$Display`.
- **Tests-mixed:** Obey files for the GPU tests, `mx-gpu-glbench`, `mx-gpu-egl-window` and `mx-gpu-gles-window`, and the ReadMe says what they show.

## 20.3.5-21: !MesaLibs brings the loader mixed programs need

!MesaLibs now carries the ld-riscos/so/2 loader and SOManager 3.04, and copies them into !SharedLibs when it boots, as !GTKLibs does, so a !SharedLibs from PackMan (SharedLibs 4.0, which has only the so/1 loader) is all mixed programs need besides it.

- **`!MesaLibs.SharedLibs`:** `SOManager` (3.04), `lib.ld-riscos-eabihf/so`, `lib.ld-riscos/so/2` (a link, type &1C8) and `COPYRIGHT-ld`, the files !GTKLibs 3.24.52-21 ships, with SOManager 3.04's date (27 May 2021) kept on the three.
- **`!Boot` and `!Run`** copy them into the booted !SharedLibs (`<SharedLibs$Dir>`, else `Boot:Resources.!SharedLibs`, only if its `lib` exists): the loader only where it's missing, SOManager only where it's missing or older (`Copy ... ~C~DFN~S~V`). Nothing else in !SharedLibs is touched.
- **`!Help`** says so; LICENCES.txt section 15 has the loader's notice.
- **Host tests:** dEQP-EGL builds again (its `--wrap` link options moved from every program, which broke CMake's own checks, to the platform's libraries).

## 20.3.5-20: the Pi 4's GPU on native RISC OS

OpenGL and OpenGL ES programs can now be drawn by the Raspberry Pi 4's GPU on native RISC OS 5, through RISC3D and the V3DRender module, with Mesa 26.1.6's v3d driver in a GPU library (`libMesaGPU`) beside the software renderer. RISC3D decides between the GPU and software; programs opt in once, at link time, with `-lMesaGPU`. Also: full screen frames that are late no longer wait for another vsync, `EGL$SwapInterval`, RISC3D client 0.9, and tools to see where a GPU program's time goes (`V3DM$Stats`, `V3DM$Why`).


- **`V3DM$Why`**: a line on stderr for each job Mesa's v3d driver submits, with the reason (a flush, a read of something a job writes, a write of something a job reads, a BO in use, or direct) and where it was asked from, as offsets to look up in the link map that `build-shared.sh` now keeps for each shared library (`stage/shared/obj/*.map`). For programs that submit several jobs a frame (YSFlight: about 9).

- **GPU (V3DRender 0.13): screen memory imported as uncached.** When the GPU draws straight into screen memory or screen banks, the import is marked `DRM_RISCOS_IMPORT_UNCACHED` if the memory's dynamic area isn't cacheable (and, for the screen, RISC OS's screen cache is suspended), so V3DRender no longer cleans and invalidates it around every frame (8 MB at 1080p). Older modules refuse the flag and the import is made again without it.
- **`V3DM$Stats` shows GPU time** (V3DRender 0.13 `DRM_IOCTL_RISCOS_FILE_STATS`): every 5 s, a second line with this program's jobs and their time on the GPU per queue (bin, render, TFU, CSD, clean), so a slow program shows whether it waits for the GPU or the CPU.

- **EGL, full screen direct rendering: late frames don't wait for another vsync.** A one-buffer full screen surface drawn straight into screen memory (as the GPU draws full screen) waited for the next vsync on every swap, so a program taking a little longer than one display frame ran at half the display's rate (30 fps on a 60 Hz screen). It now waits only until its swap interval has passed since the last frame, as screen banks do. The sprite plot is unchanged (it is timed to start after a vsync).
- **EGL: `EGL$SwapInterval`.** `*Set EGL$SwapInterval 0` (to 4) replaces the swap interval of every program, to find out whether vsync waits are holding a frame rate down. Host harness: 581 checks.

- **The Raspberry Pi 4's GPU on native RISC OS** (branch v3d): where
  RISC3D lists a GPU module (V3DRender 0.11 or later on a Pi 4; !RISC3D
  0.04 in !Boot.Resources loads RISC3D at start-up, and RISC3D loads the
  machine's GPU driver itself, so nothing else is needed), EGL and
  OSMesa draw on the GPU, through RISC3D as on RISC OS on Linux. The
  program's own copy of Mesa 26.1.6's v3d driver does the drawing: the
  GPU library, `libMesaGPU` (every name hidden but one, so it lives
  beside Mesa 20.3.5, which stays the software renderer). Programs don't
  choose between the GPU and software: RISC3D decides, by the driver it
  has loaded, and the program has no code for it. A program carries the
  GPU library by linking `-lMesaGPU` after `-lOSMesa` (mixed:
  `libMesaGPU.so.1` in !MesaLibs) or `-Wl,-u,riscos_mesa_gpu -lMesaGPU`
  (static); programs that don't, including all those linked before, draw
  in software on a native Pi 4 as before.
  - Windows, direct full screen and screen banks are drawn by the GPU
    straight into their own memory, as Mesa 20.3.5 draws them (V3DRender
    0.11's memory import): nothing is read back. Other surfaces and OSMesa
    buffers are read back from memory the CPU sees cached.
  - On the owner's Pi 4 (static test programs, test 13): a 640x480
    window at 365 fps (software: about 100 fps on textured scenes), full
    screen 1920x1200 at the display's 60 fps, glbench 1.6-2.8 ms a frame
    against 9.7-13.6 ms in software for textures, blending, triangles,
    GLSL and fog. OpenGL 2.1 (compatibility) and OpenGL ES 1.1 to 3.1.
  - Screen banks still don't switch in step with the display on the Pi 4
    (as in software): they stay opt-in.
  - Not yet: closing the GPU when a command-line program crashes (the
    Wimp's close-down covers desktop programs); one thread drawing.

- **RISC3D client 0.9** (was 0.8), inside libOSMesa:
  - **Faster draws from a program's own arrays:** each draw sends only the
    vertices it uses, from the lowest index to the highest. That's the
    case for games that draw many strips from one set of arrays, such as
    TORCS. On a Pi 4, RISC3D's own track test went from 2.4 to 18.9 fps
    with riscos-risc3d 0.8-1 or later.
  - **No more abort when a program quits:** a GL call after RISC3D's
    end-of-program clean-up is now dropped. freeglut's and EGL's own
    clean-up ran after it and ended in "EMT trap" or a data abort.
  - It asks nothing more of the C library than 0.8, so programs linked
    mixed against 20.3.5-19 get it by updating !MesaLibs.
- **New test, multitex:** two texture units selected with the ARB names
  (glActiveTextureARB, glClientActiveTextureARB, glMultiTexCoord2fvARB) as
  TORCS and plib do, through freeglut, in immediate mode and with client
  arrays; static in the tests, mixed in tests-mixed. RISC3D's end-to-end
  check on the build machine also checks the ARB and core names.
- **New test, texload:** textures loaded the way plib loads TORCS's
  (a proxy check, internal formats 3 and 4, each mipmap level uploaded on
  its own, GL_LINEAR_MIPMAP_LINEAR) and drawn from client arrays,
  including draws whose vertices don't start at 0, and the state that
  glPopClientAttrib and glPopAttrib must restore after a multitextured
  draw (the client and server texture units, units 1 and 2's arrays off),
  and plib's leaves: vertex, normal, texture-coordinate and colour arrays
  together, lit and unlit; and TORCS's reduced scene resolution (the scene
  copied into a texture with glCopyTexSubImage2D or glCopyTexImage2D and
  drawn full size).

## 20.3.5-19: the GPU through RISC3D, shared libraries for mixed programs

- **RISC3D: the GPU behind the same OpenGL.** Where the RISC3D module has
  a driver (on RISC OS on Linux: Linux3D, which has Linux's graphics
  driver draw, the Pi 4's V3D GPU), programs draw with the GPU instead of
  riscos-mesa's software renderer, unchanged. Anywhere else, OpenGL is
  drawn in software exactly as before.
  - **What goes to RISC3D:** OpenGL up to 3.1 (compatibility profile) and
    OpenGL ES 1.1 to 3.1, through EGL, SDL 2, freeglut and DispmanX, and
    programs that use OSMesa directly on their own buffer. A context with
    no version asked for gets the highest RISC3D has (GL 3.1, ES 3.1 for
    an ES 2 request on a Pi 4), as Mesa's own EGL does. OpenGL 3 and
    OpenGL ES 3 exist only through RISC3D: without it they are refused as
    before. GL 3.2 and core profiles: refused.
  - **One choice:** `riscos_mesa_pick_renderer(api, major, minor)`
    (`EGL/eglext_riscos.h`), which eglCreateContext, SDL's GL windows and
    OSMesa all follow. Stays in software: `LIBGL_ALWAYS_SOFTWARE` or
    `RISC3D$Disable` set (system variables); a RISC3D driver that itself
    draws in software (RISC3D_Info's flag, riscos-risc3d 0.7-1 and later:
    Linux with no GPU driver, as under QEMU), for anything riscos-mesa
    can draw (`RISC3D$Force` overrides); and what RISC3D can't do:
    contexts sharing objects, accumulation buffers, colour index, OSMesa
    buffers of float or 16-bit components.
  - **SDL 2:** GL windows go through EGL by default where RISC3D draws
    (before, only with a render size or overlay). `SDL_RISCOS_GL_EGL` `0`
    keeps the sprite path, which is OSMesa and so follows the same choice.
  - **OSMesa programs:** OSMesaMakeCurrent on the program's buffer draws
    through RISC3D, and the frame is copied into the buffer at glFinish
    and glFlush, another MakeCurrent and OSMesaGetColorBuffer;
    OSMesaGetDepthBuffer reads the depth back. A program that writes into
    its buffer between frames itself would see that overwritten: set
    `LIBGL_ALWAYS_SOFTWARE` for it.
  - **Frames:** eglSwapBuffers takes each frame from RISC3D into the
    window (or screen bank) and shows it as before; glFinish fills
    pbuffers and pixmaps; `EGL$Overlapped` 1 overlaps frames (a frame of
    latency). Where RISC3D can put frames on a display plane (rol-fb's
    overlays), a window's frames go there instead, under the desktop's key
    colour, with nothing read back (not yet seen on a Pi: see below).
  - **EGLImage textures** are copies on a RISC3D context: a later change
    to the sprite needs glEGLImageTargetTexture2DOES again. A program that
    relies on the texture following the sprite asks for software with the
    new `EGL_RISCOS_renderer` extension's `EGL_CONTEXT_SOFTWARE_RISCOS`;
    `eglQueryContext` with it says which renderer a context got.
    `EGL_VERSION` mentions RISC3D when it draws.
  - **Inside:** RISC3D's client library 0.8 (`risc3d/`, MIT, tag v0.8) and
    the choice are in libOSMesa (`osmesa/`), which EGL and SDL sit on.
    New Mesa patches: `riscos-dispatch` (`OSMesaMakeDispatchRISCOS`,
    `OSMesaSetDispatchRISCOS`: the gl* entry points call RISC3D's
    functions at no cost per call) and `riscos-osmesa-risc3d` (OSMesa's
    routing; `OSMESA_SOFTWARE_RISCOS`, which EGL's own contexts use).
    About 300 KB more in a static program.
  - **Tried on a Pi 4** (RISC OS on Linux, riscos-risc3d 0.7-1, V3D):
    egltest's checks "V3D 4.2.14.0 (RISC3D, Linux GPU)", 42 of 43 (only
    "sprite changed": the EGLImage texture is a copy); egltest in a
    window at the display's 58 fps; ClassiCube (mixed) 41 fps (4 to 7 in software) and
    OpenLara with shaders (mixed) 50 fps through RISC3D (12 to 16 in
    software). Display-plane frames have not yet been seen on the Pi:
    windows were read back and plotted. OpenGL 3, OpenGL ES 3 and ES 1.1
    through RISC3D were checked on the build machine and under QEMU, and
    on the Pi by RISC3D's own kits.
  - **Host checks:** the harness against a fake RISC3D (575 checks), and
    `r3d_e2e` with RISC3D's own client and Linux helper (26 EGL and 23
    OSMesa checks; the pictures match software's).
  - After replacing !MesaLibs, restart: libraries already loaded stay in
    use until then.
- **GLES 1.1: GL_OES_vertex_array_object works** (new Mesa patch
  `riscos-es1-vao`). The extension was listed for ES 1.1 but its functions
  were only in ES 2's dispatch, so glGenVertexArraysOES and the others
  were "unsupported function called". Found by RISC3D's estest.
- **Built with riscos-crossdev 1.11: UnixLib 5.0.3.7**, PThreadTicker
  0.04 (its "in use" error has its own number; the devkit and tests ship
  it). No struct or argument changes.
- **Shared libraries for mixed programs (test).** With riscos-crossdev
  1.11, a program can have UnixLib linked in and load the devkit's
  libraries as shared libraries through !SharedLibs, sharing one copy of
  each between programs. The static libraries are unchanged and still
  what everything is built with.
  - The devkit has them in `lib/shared`: `libOSMesa.so.8`, `libEGL.so.1`,
    `libGLU.so.1`, `libglut.so.3`, `libSDL2-2.0.so.0` and
    `libopenal.so.1`.
  - **!MesaLibs** is the same libraries as a pack users put in
    `!Boot.Resources`. It's in the devkit (`riscos/!MesaLibs`) and a
    download of its own.
    - Its icon is three meshing gears, red, green and blue, after the
      gears demo that has come with Mesa since its early days. It's drawn
      by `tools/mkmesalibsicon.py`, in the same style as !GTKLibs' icon.
    - Its `!Boot` and `!Run` lift RISC OS 5's 128 MB clamp on dynamic
      areas, as !GTKLibs does: they run `DAClamp`, a 36-byte Utility
      calling OS_DynamicArea 8,0,-1,0. !SharedLibs puts every shared
      library in one dynamic area, sized when the first program loads one;
      with the clamp, Iris and a GTK program together didn't fit.
  - `docs/porting/mixed.md` explains how to link and package a mixed
    program. Its `!Run` sets the WimpSlot, and two library directories are
    separated with a semicolon (`"LD_LIBRARY_PATH=/GTKLibs:;/MesaLibs:"`);
    a colon alone doesn't work.
  - `build/build-shared.sh` (or `SHARED=1 build/build-all.sh`) builds every
    library again, position-independent (`RO_PIC=1`: `stage-pic`,
    `build-ro-pic`), and links each into a `.so` with no UnixLib,
    libstdc++ or libgcc of its own. riscos-crossdev's
    `check-shared-lib.sh` passes on each.
  - New Mesa patch `riscos-pic`: `swrast/s_triangle.c` is built on its own
    so that the position-independent build can give it `-fno-gcse-lm`
    (GCC 10 stops with an internal error otherwise). `-fno-gcse`, tried
    first, made glbench's tris scene 29% slower than static on a Pi 4.
    The static library's code is the same.
  - Programs linked mixed against the 20.3.5-19 test builds (19j) keep
    working: no library needs anything more from UnixLib than then, which
    `build-shared.sh` checks (`build/mixed-imports/`), since a mixed program
    exports only the UnixLib functions its libraries needed when it was
    linked.
  - New `riscos-mesa-tests-mixed` zip: glbench, egltest, glestest,
    sdlgltest, sdlfbtest, glutest and altest linked mixed, with Obey files
    and a copy of !MesaLibs, to compare with the static ones. They pass
    riscos-crossdev's `check-all.sh` and `check-mixed-package.sh`.
    glbench is 0.5 MB mixed against 8.7 MB static.
  - Tried on RISC OS on Linux (ROM 5.31-24, NativeSupport 0.45): all the
    mixed tests, ClassiCube built mixed, two programs sharing one copy
    of the libraries, and !MesaLibs booting from `!Boot.Resources` with
    the clamp lifted.
- **Every test Obey file and every application's `!Run` sets the
  WimpSlot**: the tests, the devkit examples, and the hello_pi, freeglut,
  mesa-demos and SDL ports. All are ELF programs, which stop with
  "Wimpslot not big enough to run ELF program" when started with a Next
  slot smaller than they need. A Pi with a large Next slot didn't show it;
  RISC OS on Linux's image, with a smaller one, did.
- **egltest: the EGLImage checks draw into a pbuffer of the image's
  size.** They drew the 96x96 sprite into the 128x64 pbuffer, so its top
  32 rows were clipped and "textured quad shows the sprite" and "sprite
  changed" failed with 3072 pixels differing, on a Pi 4 as well. The
  EGLImage code itself was right: both pass now (43 checks).
- **SDL: how much sound is queued is a setting, and more by default.**
  The RISC OS audio driver kept three SDL buffers (at least 60 ms) queued
  in StreamManager, so with a game's usual 1024-sample buffers about 70 ms:
  any moment longer than that when the game's threads didn't run (a long
  plot, a busy desktop) made the sound break up. Ports worked round it by
  asking SDL for 4096-sample buffers (OpenTTD, fheroes2, Freeciv; Warzone
  2100 through OpenAL's `period_size`), which queues about 280 ms but also
  delays every sound effect that much. Now the queue is set on its own:
  `SDL_RISCOS_AUDIO_QUEUE_MS` (a hint or a system variable, 20-2000 ms),
  default 150 ms, never less than three buffers (so 4096-sample buffers
  still give about 280 ms). New host check `sdl-audio`: the queue against
  a fake SharedSoundBuffer playing in real time, including stalls shorter
  and longer than the queue. Not yet tried on a Pi.
- **OpenAL mixes 2048 samples at a time on RISC OS** (was 1024): about
  150 ms queued with the SDL change above, without the quarter-second
  delay of the 4096 some ports had set. The system variable
  `OpenAL$PeriodSize` changes it (OpenAL's `period_size`), so a program's
  `!Run` can set it without shipping an `alsoft.conf` and a config
  directory for it to be found in.

## 20.3.5-18: SDL 2.32, semaphores that work, mouse look

SDL is now 2.32.10, the last SDL 2 release, and the devkit is built with
riscos-crossdev 1.10 (UnixLib 5.0.3.6). SDL programs get keyboard focus
events, pointer warping and relative mouse mode (mouse look in first
person games). Semaphores work: SDL's timed waits and timer thread, and
OpenAL's background thread, sleep instead of spinning, which leaves more
time for the game. OpenAL mixes with NEON, and software-drawn SDL games
through the overlay copy only what changed. Rendering is the same as
20.3.5-17. Programs need relinking with the new devkit, and with
riscos-crossdev 1.10, to get all of it. Tested as test build 18e on a
Raspberry Pi 4 with RISC OS 5.31, and separately on RISC OS on Linux.

- **SDL 2.32.10** (was 2.26.0): two years of upstream fixes and the
  functions added since 2.26 (such as 2.28's `SDL_HasWindowSurface` and
  `SDL_DestroyWindowSurface`), which newer ports call. The RISC OS overlay
  (`patches/sdl2`) does the same as before; SDL's own RISC OS driver
  changes since 2.26 are taken in (the message box entry in the driver
  table), except that it doesn't make windows full screen only. Ports
  that take the overlay (riscos-openttd) must move to SDL 2.32.10 with it.
- **SDL: keyboard focus events** (reported by the ClassiCube port). The
  desktop's input focus (Gain_Caret / Lose_Caret) is now SDL's keyboard
  focus, so programs get `SDL_WINDOWEVENT_FOCUS_GAINED` and `FOCUS_LOST`
  and `SDL_GetKeyboardFocus` works; single tasking full screen always
  has the focus. Before, a program that waited for focus (ClassiCube's
  pause menu: "Back to game" did nothing) waited for ever. Programs that
  act on focus (pausing, releasing keys or the mouse) now do so when
  another window is clicked.
- **SDL: `SDL_WarpMouseInWindow` and relative mouse mode** (mouse look in
  first person games). The warp moves the pointer with `OS_Word 21,3`,
  through the window scale and any render size, and reads back as the
  same pixel. In relative mode the pointer is kept in the middle of the
  window and each event pump reports how far it moved, in window pixels,
  with fractions carried over (so slow movements over a stretched picture
  aren't lost); in a desktop window only while it has the input focus.
  The pointer mapping is now one function (`RISCOS_GetPointerMap`) for
  both directions. New sdl-wimp harness checks (89).
- **Semaphores work** (UnixLib 5.0.3.6, asked for by riscos-mesa). Before,
  UnixLib's `sem_timedwait` was a stub that always failed, and `sem_wait`
  never slept (and leaked memory on every call). So:
  - SDL's `SDL_SemWaitTimeout` returned an error at once, and SDL's timer
    thread (`SDL_AddTimer`) never slept; now they wait properly.
  - SDL's `SDL_SemWait`, and OpenAL's background thread (one per
    context, waiting for the whole program), yielded in a loop; now they
    sleep. Every OpenAL program had that thread.
  - An SDL built with UnixLib 5.0.3.6 linked into a program with an
    older UnixLib would meet the stub again, so `SDL_syssem.c` falls back
    to a 1 ms polling wait when `sem_timedwait` fails with ENOSYS: the
    devkit's SDL works with any UnixLib, and best with 5.0.3.6.
  - SDL's configure treats a stub `sem_timedwait` as missing (the
    `__stub_sem_timedwait` test autoconf's `AC_CHECK_FUNC` makes), and
    `build-sdl2.sh` checks that SDL uses the real one when UnixLib has it.
  - New host check `sdl-sem`: `SDL_SemWaitTimeout` with the C library's
    `sem_timedwait` and with one that fails as the stub did.
- **OpenAL: NEON mixers** (asked for by the ClassiCube port). OpenAL
  Soft's NEON mixing and linear resampling are now built (only that file
  with NEON; the rest stays VFPv3) and used when VFPSupport says the CPU
  has NEON; `*Set OpenAL$NoNEON 1` keeps the C mixers. Only the NEON
  routines that give the same samples as the C ones bit for bit are used
  (Mix, MixRow and the linear resampler, OpenAL's default); the bsinc
  resamplers' NEON version differed in the last bit, so they stay C, as
  does HRTF. New host check `openal-neon` (with ARM=1): a fixed scene
  mixed through OpenAL's loopback device under an emulated Cortex-A8,
  NEON against C, sample for sample, in 16-bit and float.
- **EGL: overlay buffers keep a list of changed rectangles**, not one box
  round them. Each overlay buffer is brought up to date with what changed
  since it was last filled; with changes spread round the picture (a 2D
  game's dirty cells) the box was nearly the whole picture, so nearly all
  of it was copied every frame. Now up to 8 rectangles are kept apart
  (merged when they touch, or the cheapest merge when there are more). In
  the host test 4 small cells in the corners copy 4 cells' worth instead
  of the whole picture. Not measured on a Pi.
- **Built with riscos-crossdev 1.10** (was 1.4): the same compiler, with
  UnixLib 5.0.3.6 (was 5.0.3.3). Besides the semaphores, UnixLib 5.0.3.4
  and 5.0.3.5 add `rename()` of mistyped files, `///` paths, POSIX group
  and password lookups, sub-second interval timers, pthread scheduling
  attributes and `strnlen` without `_GNU_SOURCE`. No struct or argument
  changes, so the libraries work with any UnixLib from 5.0.1; the
  PThreadTicker module is unchanged (0.03). Build directories now start
  afresh when the toolchain changes.
- **A rendering check for a voxel game's terrain:** `render-alphaoff`
  draws a wall of small textured, fogged, depth-tested quads with
  `GL_ALPHA_TEST GL_GREATER 0.5` and without, and requires the same
  pixels (the alpha-test route and the fused route), on the host and on
  ARM with and without NEON.

## 20.3.5-17: software-drawn SDL games through the hardware overlay

SDL programs that draw in software (2D games such as VCMI, fheroes2 and
Julius, which use `SDL_GetWindowSurface`) can now have the same render
size and hardware overlay as GL programs: the game draws at its own
size and the Pi's display scales it, smoothly and for free, in a window
or full screen. It's opt-in, with two hints or system variables; without
them nothing changes. Full screen SDL and GLUT games no longer have the
icon bar flash over them. Rendering is the same as 20.3.5-16. Programs
need relinking with the new devkit to get any of it.

- **SDL: software framebuffers through EGL, with a render size and the
  hardware overlay** (asked for by VCMI).
  - `SDL_RISCOS_FB_RENDER_SIZE` (`WxH`) and/or `SDL_RISCOS_FB_OVERLAY`
    (`1`), as hints or system variables, give a window without
    `SDL_WINDOW_OPENGL` a window surface of the render size in ordinary
    memory.
  - Each `SDL_UpdateWindowSurface(Rects)` copies the changed rectangles
    (up to 8 kept apart) into a lockable EGL window surface
    (`EGL_KHR_lock_surface3`, no GL context) and shows them through a
    VideoOverlay overlay, scaled by the display, or else stretched by the
    sprite plot.
  - Mouse positions and window sizes are in the render size. Frames that
    would wait for a vsync are held and shown by the event loop. Full
    screen keeps a Wimp window (the overlay needs one). If no EGL surface
    can be made, the ordinary framebuffer is used.
  - SDL keeps the surface as the window's data
    `"SDL_RISCOS_FB_EGLSurface"`, so a program can ask EGL how it's shown
    (`EGL_OVERLAY_RISCOS`).
  - The no-GL SDL build (OpenTTD's) has none of it.
- **Less copying and plotting for partial updates:**
  - a surface stretched to a render size plots only where the damage
    rectangles land on the screen (rounded out a pixel), not the whole
    window;
  - each overlay buffer is brought up to date with only what changed
    since it was last filled, not a whole-frame copy per frame.
- **`EGL$OverlayStatus`:** after running a program, `*Show
  EGL$OverlayStatus` says how the last overlay-backed surface was shown
  (`overlay: 400x300 shown at 1024x768`), or why it was plotted:
  - overlays turned off with `EGL$Overlay` (RDPServer does this while a
    client is connected, and overlays never reach a remote desktop);
  - the program refused one;
  - VideoOverlay isn't loaded;
  - VideoOverlay refused to create it;
  - a size the overlay can't be shown at;
  - too big for an overlay.
- **EGL asks VideoOverlay for an overlay that can scale** (Create's "must
  scale" flag, R2 bit 0). EGL scales overlays and keeps to the sizes
  Create says they can be shown at; the Pi's limits were measured with
  this flag set.
- **The icon bar no longer flashes over full screen games** (reported for
  fheroes2). With the desktop's "bring the icon bar to the front
  automatically" option on, pushing the pointer to the bottom of the
  screen in a multitasking full screen game brought the icon bar over it
  for a moment.
  - While the pointer is over a full screen SDL window, or a GLUT game
    mode or `glutFullScreen` window, the mouse stops 2 pixels above the
    screen's bottom (its bounding box, `OS_Word 21,1`). That lowest
    reachable row counts as the window's bottom row, so scrolling at the
    bottom edge still works.
  - The whole screen comes back as soon as the pointer is over anything
    else (a menu, an error box, another task's window), when the window
    closes, on a mode change and when the program exits.
  - `*Set SDL$PointerMargin 0` and `*Set FreeGLUT$PointerMargin 0` turn
    it off, or set the margin in pixels.
- **Builds on GitHub, in riscos-crossdev's image.** `build/ci.sh` builds
  everything from a clean checkout with the image's toolchain (GCCSDK GCC
  10.2 with riscos-unixlib 5.0.3.3, the same compiler as before), makes
  the zips and devkit, and runs riscos-crossdev's checks (static linking,
  stack probes, VFPv3 only, UnixLib) on the test programs.
  - `.github/workflows/riscos-build.yml` runs it on every push.
  - `riscos-deps-update.yml` opens a pull request when riscos-crossdev
    (named in `.riscos-deps`) makes a new release.
  - With that toolchain's relocated libtool files, libtool is kept from
    reading the toolchain's `.la` files.
  - The libraries built this way render exactly as before.
- **A Pi test for software framebuffers: `sdlfbtest`** in the tests zip.
  It draws squares moving over a grid into SDL's window surface and
  sends only the changed rectangles, once per screen refresh, as a game
  does (`-r N` sets another rate, `-r 0` runs flat out, P pauses). It
  reports the frame rate, the time spent in the update call, how the
  frames were shown and `EGL$OverlayStatus`, and checks its own picture
  at the end. Obey files run it five ways: `sdl-fb-plain`,
  `sdl-fb-plot`, `sdl-fb-overlay`, `sdl-fb-whole` and `sdl-fb-full`.

**Tested on a Raspberry Pi 4.** sdlfbtest, 1024x768 window, 8 squares
moving, 60 frames a second:

| Run | Update call | Shown |
|---|---|---|
| SDL's ordinary framebuffer, 1:1 | 0.111 ms | ordinary |
| 400x300 stretched by the sprite plot | 0.277 ms | plotted |
| 400x300 through an overlay | 0.392 ms | overlay |
| the same, whole picture each frame | 0.381 ms | overlay |
| 640x360 full screen through an overlay | 0.447 ms | overlay |

Through an overlay a frame costs about the same whatever changed; plotting
the whole stretched picture took 3.8 ms. No slivers were seen when
plotted, no ghosts after a menu or window over the overlay, and full
screen was right. fheroes2 1.1.17-riscos5, built with the pointer margin,
was tried on a Pi; the GLUT margin hasn't been. All host checks pass,
including new ones for all of the above, and the rendering checks pass
under an emulated Cortex-A8.

## 20.3.5-16: windows the right size on 180 dpi desktops

On a high resolution (EX0 EY0, "180 dpi") desktop, EGL and GLUT programs
opened their windows at half the width and height they have on a normal
desktop. Now they are the same size, as SDL programs' windows already
were, with each of the program's pixels shown as 2x2 screen pixels (so a
window costs no more to draw than before). `*Set EGL$WindowScale 1`
gives back the small, sharp windows; nothing changes on normal desktops.
Rendering is the same as 20.3.5-15. Programs built with GLUT or the
devkit need relinking to get it.

- **EGL windows the right size on high resolution (EX0 EY0, "180 dpi")
  desktops.** A window opened at a program's size in pixels came out half
  as wide and high there (one OS unit is one pixel), unlike SDL windows,
  which the SDL driver doubles. New window scale: `eglWindowScaleRISCOS`
  chooses it (2 in an EX0 EY0 mode when twice the size fits, else 1;
  `*Set EGL$WindowScale 1`-`4` chooses for every program), the program
  opens its window that many times the size and passes the same value as
  the new surface attribute `EGL_WINDOW_SCALE_RISCOS` (0x3FF9,
  provisional; also `EGL_DONT_CARE` to follow the desktop, and
  `eglSurfaceAttrib`/`eglQuerySurface`). The surface keeps the program's
  size and each pixel is shown 2x2, by the sprite plot or the hardware
  overlay; work area surfaces too. Programs that don't ask are unchanged
  (pixel for pixel). Using it: freeglut (a GLUT pixel is 2x2 screen
  pixels, so windows, `GLUT_SCREEN_WIDTH`/`HEIGHT`, game mode and the
  pointer are as in a normal mode), the devkit examples 2 and 3, and the
  ports' window code (mesa-demos, OpenGL ES book). Programs built with
  freeglut or the devkit need relinking. New checks: EGL harness 506
  (window scale, its plot around work area surfaces), glut and examples
  on an EX0 EY0 screen. Confirmed working on a Raspberry Pi 4 (EX0 EY0
  desktop, test build 16a).

## 20.3.5-15: faster 3D scenes

3D scenes draw faster on CPUs with NEON (every Raspberry Pi 2 and
later), with exactly the same picture: the depth test, fog and the alpha
test use NEON, depth-tested rows of pixels take a direct route past
Mesa's general per-row work, opaque pixels skip blending, and pixels the
depth test will hide aren't textured. On a Pi 4, glbench's
racing-game-like scene takes 10.72 ms a frame instead of 20.3.5-14's
12.45 (14% less), fog 11.31 instead of 12.2 and the bilinear texture
9.90 instead of 10.4 (measured over several sessions, each change
against the one before; the other scenes are the same within about 1%).
New: `MESA_STATS`, a report of what a program draws and which route it
takes.

- **Faster depth testing and BGRA screens, with exactly the same picture**
  (new patch `riscos-depth-neon`). With NEON, the depth test works on
  eight pixels at a time, depth values are filled in four at a time, and
  programs drawing into a BGRA buffer (EGL on a TRGB screen) no longer
  convert every pixel one at a time. On a Raspberry Pi 4 (640x480):
  glbench's fog scene 12.2 -> 11.7 ms, GLSL 14.2 -> 13.6 ms, a new
  racing-game-like scene (`game`, run only when named) 12.45 -> 12.22 ms,
  or 13.03 -> 12.46 ms with a BGRA buffer (`glbench -bgra`); the other
  scenes within 1%. New check `render-depth`.

- **Less work around every span of a 3D game's triangles, with exactly
  the same picture** (new patch `riscos-span-fast`). Textured spans are
  done a whole span at a time with NEON (one divide per GL_FASTEST
  segment instead of two, and the short ends of spans as NEON groups),
  and depth-tested spans take a direct route past Mesa's general per-span
  checks. On a Raspberry Pi 4 (640x480, two sessions): glbench's
  racing-game-like scene 12.16 -> 11.32 ms (7% faster), 12.46 -> 11.57 ms
  into a BGRA buffer, fog 11.69 -> 11.16 ms; tex 1% slower (10.25 ->
  10.35 ms), the other scenes the same. (In the first session blend
  looked 4% slower, but the unchanged 15b build moved by as much between
  sessions and the second showed none.) Under emulation a TORCS-like
  scene takes 11% fewer ARM instructions a frame. New check
  `render-spanfast`.

- **`MESA_STATS`: what a program draws** (new patch `riscos-span-stats`).
  `*Set MESA_STATS <file>` before a program starts makes riscos-mesa
  count the spans it writes and write the counts to that file when the
  program ends (and every 500 depth buffer clears): depth-tested spans on
  the fast route, textured or not, and the share of their pixels that
  passed the depth test; spans on the general route and why (stencil,
  alpha test, blending, fog, clipping). Nothing drawn changes. It's there
  to show which speed-up a real program would gain from next.

- **The fast route for alpha-tested, blended and fogged games** (new
  patch `riscos-alpha-fast`), exactly the same picture. TORCS's
  `MESA_STATS` showed none of its drawing reaching the fast route above,
  because plib leaves the alpha test on for everything. Now the alpha
  test is done on that route (with NEON), opaque fragments under
  `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)` skip blending (no
  reading back of the screen), and vertex fog is done eight pixels at a
  time with NEON. Under emulation a TORCS-like scene with TORCS's
  settings takes 14% fewer ARM instructions a frame. Not yet timed on a
  Pi. New check `render-alphafast`.

- **Hidden pixels aren't textured, and pictures drawn larger are
  quicker** (new patch `riscos-zfirst`), exactly the same picture. When
  a good share of a scene is hidden (TORCS: a third), the depth test is
  done before texturing, so hidden pixels skip it. The bilinear filter's
  sums take fewer NEON instructions. And a textured quad drawn square
  to the screen (TORCS's scene stretch, a picture scaled up) reads each
  row's texels eight at a time; `*Set MESA_NO_ROWGATHER 1` turns that
  part off, to compare. On a Raspberry Pi 4 (glbench 640x480, against
  15rc2): game 11.66 -> 10.72 ms (8% faster), torcs (the game scene
  drawn as TORCS draws it) 17.82 -> 16.84 ms, stretch (TORCS's scene
  stretch) 8.99 -> 8.58 ms, tex 10.40 -> 9.90 ms, fog 11.47 -> 11.31 ms;
  the row gathers' own share is small (stretch 8.65 ms and tex 9.94 ms
  without them) but they stay on; the other scenes are the same within
  about 1%. New glbench scenes `torcs` and `stretch` (run only when
  named), new check `render-stretch`.

## 20.3.5-14: NEON texturing and blending, GLSL shaders compiled to ARM code

Drawing is much faster on CPUs with NEON (every Raspberry Pi 2 and later),
with the same picture: on a Pi 4 at 640x480, glbench's bilinear texture
scene takes 10.4 ms a frame instead of 20.0, its blending scene 10.3
instead of 20.6, and its GLSL scene 13.3 instead of 27.1. Real programs
relinked with the new devkit, timed on a Pi 4 against 20.3.5-13: TORCS
7.9 -> 10.3 fps (1.30 times), YSFlight 18.7 -> 22.1 fps (1.18 times) and
Warzone 2100 14 -> 16 fps (1.14 times), with no visible difference.
Everything except the GLSL compiler draws exactly the same pixels as
before; `*Set MESA_NO_NEON 1` turns all the NEON code off, and
`*Set MESA_NO_JIT 1` only the GLSL compiler. Machines without NEON run
the C code as before. Against plain
Mesa 20.3.5, glbench's six original scenes now take 46 ms in all instead
of 214 (4.6 times as fast).

- **Programs linked with UnixLib 5.0.3.3** (was 5.0.3.1): riscos-unixlib's
  fixes since then include `LLONG_MIN` (a positive number before),
  threads waiting in `read()`/`write()` and stdio letting other threads
  run, `fork()` with threads, and a heap gap that capped later heap
  areas. Still PThreadTicker 0.03. riscos-mesa's libraries contain no
  UnixLib, so programs built with the devkit use whichever UnixLib their
  toolchain has.

- **GLSL shaders compiled to ARM code (a JIT)** (new patch
  `riscos-glsl-jit`). Runs of shader arithmetic between the loops, IFs,
  discards and texture reads are compiled into NEON code that works on
  four pixels at once, keeping values in registers; the interpreter runs
  the rest and calls the compiled code. Under emulation glbench's GLSL
  scene takes 55% fewer instructions (including less work around every
  batch of pixels, which applies without the JIT too). On a Raspberry Pi
  4 (glbench, 640x480) the GLSL scene went from 27.1 ms to 12.9 ms a
  frame (2.1 times as fast; 26.9 ms with the JIT turned off). Not
  bit-identical, by decision: sin, exp, log, pow and 1/sqrt(x) use their
  own approximations (about 1 part in 10 million), so a colour can be 1
  in 255 out here and there. Only on CPUs with NEON; `*Set MESA_NO_JIT 1`
  turns it off. New check `glsl-jit` (typical and random shaders, JIT
  against the interpreter, under qemu-arm; also run on the Pi). The Pi
  run found one random shader whose a / a came out just under 1 with the
  JIT, which mod() turned into a big difference: 1/x now divides exactly
  as the C code does, and that set of 400 shaders has no pixel more than
  2 out under emulation; the re-run on the Pi passed.

- **GLSL shaders that need more than 256 temporaries now work** (new patch
  `riscos-temps`). Mesa usually compacts a shader's temporary values, but
  not when it indexes an array at run time, and beyond 256 it read zeros
  and lost writes: wrong colours, and loops that never ended (Mesa then
  printed "Infinite loop detected in fragment program" and gave up on the
  pixel). A Mesa 20.3.5 limit, not something the JIT introduced; found
  through the JIT's random-shader check. New check `glsl-temps`.

- **Faster bilinear texturing, with exactly the same picture** (new patch
  `riscos-tex-neon`). The commonest textured drawing (a smooth-filtered
  RGBA or RGB texture, modulated by the colour or replacing it, and RGB
  textures drawn with the GL_FASTEST hint too) works on four pixels at a
  time with NEON, and the rounding it does for every pixel no longer
  calls the C library. On a Raspberry Pi 4 an earlier build of this,
  for RGBA textures only, took glbench's tex scene from 19.95 ms to
  11.16 ms a frame (1.8 times as fast; 17.46 ms with NEON turned off,
  from the rounding change alone), and the new check `render-texspan`
  gave the same result with and without NEON there, as under emulation.
  The current build, timed on a Pi 4 at 640x480: tex 10.39 ms; an RGB
  texture 10.13 ms against 16.07 ms with NEON turned off (1.6 times as
  fast); an RGB texture with GL_FASTEST 8.19 ms against 10.49 ms (1.3
  times); the other scenes unchanged. glbench has two extra scenes, run
  only when named: `texrgb` (a GL_RGB texture) and `texfast` (GL_RGB
  with GL_FASTEST).

- **Faster transparency, with exactly the same picture** (new patch
  `riscos-blend-neon`). Alpha blending with glBlendFunc(GL_SRC_ALPHA,
  GL_ONE_MINUS_SRC_ALPHA), the usual way of drawing see-through things,
  works on eight pixels at a time with NEON, and smooth-shaded and
  one-colour drawing fill their colours four pixels at a time. On a
  Raspberry Pi 4 glbench's blend scene went from 20.6 ms to 10.25 ms a
  frame (twice as fast; 21.16 ms with NEON turned off). New check
  `render-blend` gives the same result with and without NEON.

## 20.3.5-13: ETC1 textures, OpenGL ES 2.0 code in desktop GL, full screen swaps that don't block

OpenGL ES programs written for the Raspberry Pi's GPU can load their ETC1
textures, OpenGL ES 2.0 shaders and calls work in a desktop OpenGL 2.1
context, and a full screen program can ask whether its next swap would
wait for the vsync and do other work instead. Existing programs draw
exactly as before; the one change they may see is that a full screen
swap interval of 2 or more counts from the last frame shown. Tested on a Pi 4: all three (the ETC1
and ES 2.0 checks give the same results as on the host; a light full
screen scene got 5.6 ms a frame back, with no more tearing).

- **ETC1 textures in OpenGL ES** (`GL_OES_compressed_ETC1_RGB8_texture`,
  new patch `riscos-es-extras`). ETC1 is the texture format the Raspberry
  Pi's own GPU uses, so ES code written for the Pi often ships its
  textures that way; they failed to load before. They are decoded once,
  when loaded, and then draw as fast as any RGB texture.
  `glCompressedTexSubImage2D` updates them in whole 4x4 blocks. New check
  `render-etc1` (every texel against an ETC1 decoder written from the
  specification, sub-images, mipmaps, the errors).
- **OpenGL ES 2.0 code in a desktop GL context**
  (`GL_ARB_ES2_compatibility`): `#version 100` shaders with precision
  qualifiers, `glClearDepthf`, `glDepthRangef`,
  `glGetShaderPrecisionFormat` and `GL_FIXED` vertex attributes now work
  in an OpenGL 2.1 context, so a renderer written for GLES2 builds for
  desktop GL as well. New check `glsl-es2compat`.
- **Pi tests for these:** `gl-etc1` and `gl-es2compat` in the tests zip
  run the two rendering checks on RISC OS itself. Both passed on a
  Raspberry Pi 4 (2026-10-06), line for line the same as on the host and
  under emulation.
- **Full screen: `eglSwapWouldWaitRISCOS` now works for the sprite plot**
  (the default full screen method), as riscos-ffmpeg's Reel asked. The
  plot has to start just after a vsync, so a swap always waited for one,
  blocking the program for up to a frame (about 8 ms on average at
  60 Hz). Now `eglSwapWouldWaitRISCOS` says `EGL_TRUE` unless that vsync is
  due within 3 ms, so a program that asks between short pieces of work
  (decoding video) swaps without blocking for more than 3 ms. The library
  learns the vsync timing from the first few swaps and the HAL counter;
  until then, or without one, it says `EGL_FALSE` and the swap waits as
  before. Programs that don't ask are unaffected. Also: with a swap
  interval of 2 or more, the interval now counts from the last frame
  shown (a frame that took longer to draw no longer waits the whole
  interval again), as with screen banks. New test `egl-full-nowait`
  (`egltest -f -k`); the EGL host harness checks the timing with a fake
  clock (479 checks). On a Raspberry Pi 4 (1920x1200 full screen, 60 Hz,
  a light 3.4 ms scene): time blocked in the swap, plot included, went
  from 13.3 ms to 7.7 ms a frame, 5.6 ms a frame handed back to the
  program, still 59.9 fps. With a 9.6 ms scene there is little to hand
  back (0.4 ms: drawing and the 6 ms plot fill the frame), but it ran at
  59.9 fps against 58.0. A sweeping bar tore no more than without it.
  `egltest -k` no longer counts the freed time as drawing time.
- **Docs brought up to 20.3.5-12:** the EGL guide's glbench table (Pi 4,
  now with the fog scene) and speed advice (24-bit depth buffers clear
  fastest, colour material, fog, GL_BLEND off for opaque drawing, NEON
  and `MESA_NO_NEON`); the README's Pi results and GLUT game mode; the
  devkit guide's speed tips; the freeglut demos' ReadMe; DECISIONS on
  run-time-checked NEON.

## 20.3.5-12: faster drawing and shaders, GLUT game mode at any size, fixes from a code audit

Most 3D programs draw faster, with exactly the same picture apart from
fog (at most 1 in a colour channel). glbench on a Raspberry Pi 4, against
an early 20.3.5-12 development build: the GLSL scene takes 29% less time
(38.0 to 26.9 ms a frame), depth clears 62% less, fog 52% less, lit
drawing 12-43% less and textured drawing 17% less. GLUT game mode
draws at the size the program asks for, and SDL key presses no longer
repeat every frame. Also fixes from a code audit of EGL, SDL and Mesa's
fast paths. Tested on a Pi 4: the speed-ups, the SDL key repeat, title
bar clicks and pointer fixes; the rest on the host and under an emulated
Cortex-A8.

- **GLSL shaders use NEON where the CPU has it, with exactly the same
  picture** (new patch `riscos-glsl-neon`). Simple shader instructions
  (add, multiply, multiply-add, min, max, compare, dot products, moves)
  are worked out for four pixels at once. NEON treats tiny numbers and
  NaNs differently from the VFP code, so wherever one turns up the
  instruction is worked out again the old way: the output is bit-identical
  (about 8,400 generated test shaders, and a new check `glsl-special` of
  denormals, NaNs and infinities, under qemu-arm with NEON and without).
  CPUs without NEON run the old code, at the same speed; setting the
  system variable `MESA_NO_NEON` turns it off. glbench on a Raspberry Pi 4,
  640x480, three interleaved runs each: glsl 28.89 ms to 26.93 ms per
  frame (7% less, 34.6 to 37.1 fps); the other scenes the same.
- **Faster GLSL shaders, with exactly the same picture** (new patch
  `riscos-glsl-wmask`). The shader interpreter works out only the
  components an instruction writes (most instructions in a compiled
  fragment shader write one), and checks its cached copy of the shader a
  word at a time rather than a byte at a time. ARM instructions per frame
  under qemu: glbench's glsl scene 29% fewer (22.6M to 16.1M, with
  UnixLib's memcmp), a vertex-heavy GLSL scene 30% fewer. Every GLSL
  rendering check, about 8,400 generated test shaders and glbench's
  scenes give bit-identical output. glbench on a Raspberry Pi 4,
  640x480, three interleaved runs each: glsl 36.94 ms to 29.07 ms per
  frame (21% less, 27.1 to 34.4 fps); the other scenes, which don't use
  shaders, the same.
- **Faster with no change to the picture** (new patch `riscos-exact-speed`;
  every rendering check and glbench scene is bit-for-bit the same).
  glbench on a Raspberry Pi 4, 640x480, ms per frame (12g against this,
  three interleaved runs each, all within 0.02 ms):

  | Scene | Before | After | |
  | --- | --- | --- | --- |
  | clear | 1.51 | 0.58 | 2.6 times as fast |
  | cube | 3.11 | 1.78 | 43% less |
  | tex | 24.15 | 19.98 | 17% less |
  | tris | 11.07 | 9.78 | 12% less |
  | glsl | 38.01 | 36.74 | 3% less |
  | fog | 25.20 | 12.12 | 2.1 times as fast |
  | blend | 20.69 | 20.57 | the same |

  - clearing a 24-bit depth buffer (what EGL, SDL and GLUT use) is a
    plain fill: every 3D program clears it each frame;
  - 2D and orthographic textured drawing skips a multiply and two
    conversions that can't change the result;
  - with `GL_COLOR_MATERIAL` the light/material values are worked out
    again only when a vertex's colour changes (11% fewer instructions in
    a lit scene coloured per polygon; not in glbench);
  - the integer fog read and wrote pixels with `memcpy`, a library call
    on ARM: it now reads them directly.
- **GLUT game mode draws at the resolution the program asks for**
  (`glutGameModeString`), stretched over the screen, instead of always at
  the desktop's: a program asking for 640x480 on a 1920x1080 desktop draws
  a seventh of the pixels it did. The program sees that size, and the
  pointer is mapped to it. Game mode asks for a hardware overlay
  (VideoOverlay, on a Raspberry Pi), which stretches the frame and saves
  copying it to the screen; other machines plot it, stretched, as before.
- **GLUT single-buffered windows aren't copied to the screen again and
  again while nothing draws**: with a timer set, they used to be shown
  every 20 ms whether it had gone off or not (50 copies a second for a
  program with a one-second timer). They're now shown after a timer runs,
  and what a timer draws is shown before the wait for the next one.
- GLUT: closing the game mode window with
  `GLUT_ACTION_GLUTMAINLOOP_RETURNS` set no longer frees it twice.
- **Fixes from a code audit** (2026-10-04):
  - **Drawing into a framebuffer object could land in the window**
    (depth-tested, untextured drawing, with any EGL, SDL or GLUT context),
    and crashed with one larger than the window. OSMesa's own fast
    triangles are now only used for the window, and not with
    GL_DEPTH_CLAMP, which they ignored. GL_CLAMP with a GL_LINEAR filter
    under GL_FASTEST lost the border colour. New Mesa patch
    `riscos-audit-fixes`, checked by the new `render-paths`.
  - **EGL:** when a window surface's buffer couldn't be re-made (a resize
    or mode change with memory short, or eglMakeCurrent whose read
    surface's window had gone) the current context drew into freed
    memory. A new sprite is now made before the old one is freed, and a
    context is never left on a freed buffer. Work area surfaces (and
    DispmanX windows) larger than 4096 are refused: their size maths
    overflowed into a sprite far too small. eglMakeCurrent with the same
    context on other surfaces now flushes first, so what it drew lands in
    the old surface.
  - **SDL:** `sdl2-config` and `sdl2.pc` now give `-lEGL`, so ports built
    with pkg-config, CMake or autotools link. In a window, clicks and drags
    on the title bar and border icons no longer reach the program, and
    the pointer's row is no longer one out (the top row can be reached).
    Relink to get these.
- **SDL: a key press no longer repeats on every frame** (reported by the
  fheroes2 port). The RISC OS driver sent every held key again at each
  poll, so SDL gave a repeat (`event.key.repeat`) each frame: a 100 ms tap
  at 60 fps arrived as a press and about 6 repeats, and programs that act
  on every KEYDOWN acted several times (fheroes2's quit dialog closed
  straight away). Now a press is sent once, and a held key repeats as on
  the desktop, after the keyboard's auto-repeat delay and at its rate
  (none after `*FX 11,0`). New test `sdlkeys` (Obey file `sdl-keys`)
  counts the events; the host harness checks the timing. Relink to get
  the fix.
- **Fog is faster** (new patch `riscos-fog-span`). Fog on triangles used
  to be blended in floating point for every pixel, with a division and
  six conversions. Now it's done in integers, and with the default fog
  hint the fog amount is worked out exactly every 8 pixels and
  interpolated in between. Pictures change by at most 1 in a colour
  channel. Asked for by the YSFlight port, whose fogged sky and ground
  spent 15-17% of a frame in fog. On the host, Mesa's fog work is 14%
  less and glbench's new `fog` scene 4% faster. On a Pi 4 the fog scene
  takes 12.1 ms a frame instead of 25.2 (with the memcpy fix below).
  New check `render-fog` compares fog with the expected value worked out
  from each pixel's depth; `render-tex`'s fogged cases have new hashes.
- SDL overlay: `sdl2-configure.ac.simd.p` didn't apply after the GCCSDK
  autobuilder's own `configure.ac.p`, which adds lines at the same place,
  so riscos-openttd's SDL build stopped (reported by riscos-openttd). The
  ARM blitter checks now go earlier in the RISC OS section, and
  `tools/sdl-overlay-regen.sh --check` checks the configure patches apply
  after the autobuilder's too. No change to what is built.
- **glPushMatrix after glBegin/glEnd drew with the wrong matrix** (a Mesa
  classic swrast bug, new patch `riscos-push-flush`). Found by the Warzone
  2100 port, whose skirmish screen lost its buttons; any OpenGL 1.x program
  that pushes a matrix right after immediate-mode drawing could lose what
  it drew. Relink to get the fix.
- **The output helpers lost stderr on RISC OS** (`riscos_output.c`,
  `riscos_wimpwin.c`): RISC OS lets a file be open for writing only once,
  so the second `freopen` failed and closed stderr. stdout now shares the
  file with `dup2`. `riscos_output.c` can also send output to a default
  (`-DOUTPUT_DEFAULT='"/dev/null"'`). Found by the Warzone 2100 and Freeciv
  ports.
- **No build paths in released programs:** `-ffile-prefix-map` in the
  build flags, and `build/package.sh` refuses to package a program or
  library that names the build machine's directories (6 programs did).
  Changing the compiler flags now rebuilds Mesa, SDL and GLU from fresh.
- **ARM checks with RISC OS's alignment rules:** `tests/host-harness/qemu`
  builds a QEMU that traps unaligned accesses as RISC OS does (from the
  riscos-ffmpeg port); `QEMU_ALIGN=` runs the Mesa checks under it.
- **Porting guide:** what other ports learnt: open a file for writing
  once, the 128 MB dynamic area limit, keeping the desktop alive while
  loading, the "EMT trap" at start-up (an earlier program's leftover
  ARMEABISupport record: restart), crash reports, CMake flags, old C++
  and `-fno-delete-null-pointer-checks`, AIF for TaskWindows.
- **Fixes from a code review of 20.3.5-10 and -11:**
  - EGL overlays: a window uncovered after frames were swapped while it
    was covered no longer shows the overlay's older frame again; an
    overlay whose window has been deleted is removed (it stayed over
    everything); `EGL$Overlay` is read with OS_ReadVarVal instead of
    `getenv`, which isn't thread safe in UnixLib for names with a `$`;
    an overlay is only used at sizes VideoOverlay says it can show; a
    menu or window over the parent of a child window now hides the
    child's overlay.
  - SDL: a desktop mode change between 90 and 180 dpi keeps a window's
    picture and mouse right (it fitted only full windows before), and
    SDL's desktop mode follows the change, so a later desktop-size full
    screen gets the right size; a full window that can't be made falls
    back to single tasking full screen; on the EGL path the mouse is
    right in a window taller than the screen; frames are held only on
    the event loop's thread.
  - Build and tests: `build-sdl2.sh` stops if a `.p` file doesn't apply
    (it carried on); `tools/sdl-overlay-regen.sh --check` also finds
    source changes no `.p` covers (after a `.p` was removed), says when it
    falls back to the tree's git history for pristine SDL, and copes with
    a file that is back to pristine; the `sdl-arm` test checks which CPU
    features each emulated CPU reports, and rebuilds when its options
    change; `tests/host-setup.sh` no longer lets the host build see the
    RISC OS stage's pkg-config files; CI keeps all the logs; the devkit
    examples' `make zip` works from the repository too.

## 20.3.5-11: UnixLib 5.0.3.1, so SDL's sound thread runs

Every program is relinked with UnixLib 5.0.3.1. Its most important fix
for riscos-mesa: threads now run in desktop programs that poll often,
so SDL's sound and OpenAL get time. riscos-mesa's own code is unchanged.

- **Every program is linked with UnixLib 5.0.3.1** (was 5.0.1). The fix
  that matters most here: threads now run in programs that poll the Wimp
  often. Before, a desktop program calling Wimp_Poll more often than every
  2 cs (SDL programs do) never switched threads, so SDL's sound thread
  and OpenAL's mixing got no time. Also: `ctime()` and `asctime()`
  returned a bad pointer, `read()` into a stack buffer could stop a
  program with "EMT trap", child processes tore down their parent's
  thread timer and sound, long sleeps ended early; the heap can grow past
  128 MB, and files over 2GB work for programs built with
  `-D_FILE_OFFSET_BITS=64`. riscos-mesa's libraries don't contain UnixLib,
  so the devkit's libraries work as before; relink your own programs to
  get the fixes. `build/TOOLCHAIN.md` says how to install it.
- **PThreadTicker 0.03** (from UnixLib 5.0.3.1) replaces 0.01 in the
  devkit and the test programs; programs linked with 5.0.3.1 use only
  0.03. The `RMEnsure ... 0.01` lines stay, as its ReadMe advises: with
  an older copy already loaded, a program runs its own copy of the code,
  which also works.

## 20.3.5-10: SDL gets EGL's overlay, a full screen that multitasks, and faster 2D

SDL programs can now use what 20.3.5-9 gave EGL: GL windows can draw at a
smaller size and go through the Pi's hardware overlay. Desktop-size full
screen keeps the desktop multitasking, and SDL's 2D drawing uses the
CPU's NEON or SIMD instructions. It's also the first release with 20.3.5-9's
overlays run on a Pi.

- **SDL GL windows can draw at a smaller size and use the hardware
  overlay.** Asked for by the Warzone 2100 port. Set the hint (or system
  variable) `SDL_RISCOS_GL_RENDER_SIZE` to `"WxH"` and the program draws
  at that size, stretched to fill its window or the screen; it sees a
  WxH window throughout, mouse positions included. Set
  `SDL_RISCOS_GL_OVERLAY` to `"1"` and, on a Pi with VideoOverlay, the
  display shows the frames and does the stretching. Both go through
  riscos-mesa's EGL. Without the hints, GL windows work exactly as before.
  See "Drawing faster" in `docs/porting/sdl2.md`.
- **Link change:** because libSDL2 now contains this EGL route, programs
  using the devkit's SDL2 link `-lEGL` too:
  `-lSDL2 -lGLU -lEGL -lOSMesa -lstdc++ -lz -lm`. `sdl2-config`,
  `sdl2.pc` and `openal.pc` say so already. SDL builds without GL, such
  as riscos-openttd's, are unchanged.
- **First Pi 4 figures** (2026-09-29), sdlgltest's lit cube in a
  1024x768 window: 78 fps drawing at full size (the old route), 134 fps
  drawing at 640x480 stretched by the plot, 214 fps drawing at 640x480
  through an overlay. Mouse positions were right in every corner. This
  was also the first Pi run of 20.3.5-9's overlay and render size. Not
  tried yet: menus over the overlay, full screen, mode changes, vsync.
- **Example 2 (`!GLWindow`) has a menu** with "Hardware overlay" and
  "Draw at 240x180", each one `eglSurfaceAttrib` call, and its title bar
  shows how frames reach the screen. Its `!Run` loads VideoOverlay if
  it's there.
- **Docs:** the EGL guide's "Hardware overlays" section now starts with
  a quick start, the Pi figures and a short list of things to know, with
  the exact rules after it. The SDL guide has a "Drawing faster" section
  with the two hints as code. The README, the devkit's beginner's guide
  and `egl/README.md` cover both options. New: a draft Khronos-style spec,
  `docs/khronos/EGL_RISCOS_overlay.txt`.
- **Fixes found by a code review:**
  - EGL: a TRGB config on a TBGR screen now remakes its sprite when the
    screen changes between 90 and 180 dpi at the same pixel size (it kept
    plotting at the old scale).
  - EGL: looking up a sprite image for a texture takes the lock, so another
    thread creating or destroying images can't race it.
  - EGL: `EGL_LARGEST_PBUFFER` reads back as given; invalid sprite modes
    for pixmaps are refused (the SWI's error flag is now checked); an
    overlay forgets its last buffer when it's destroyed.
  - SDL: the driver listens for Message_ModeChange, so mouse positions
    and plotting follow a desktop mode change between 90 and 180 dpi.
  - Ported programs (the eglut and esUtil helpers) ask EGL whether their
    window has an overlay instead of reading `EGL$Overlay` themselves,
    which missed "ON".
- **SDL full screen can keep multitasking** (asked for by the Freeciv
  port, whose server runs in a TaskWindow). `SDL_WINDOW_FULLSCREEN_DESKTOP`
  now gives a "full window", as RDPClient's: a borderless desktop window
  covering the screen, so other programs keep running, the icon bar pops
  up and other windows can come in front (a click brings the game back).
  `SDL_WINDOW_FULLSCREEN` still owns the screen. The hint or system
  variable `SDL_RISCOS_FULLSCREEN_WINDOW` = `"1"` makes both full windows,
  `"0"` neither (the old behaviour).
- **EGL makes no overlay bigger than 2048x1200 pixels** (or 2048 each
  way); bigger surfaces are plotted. riscos-ffmpeg's Reel found that a 4K
  overlay on a Pi 4 ran the GPU short of memory and blanked the whole
  screen. The EGL guide also says to draw text into an overlay at the
  surface's own pixels: shrinking screen-size text into a smaller frame
  makes it unreadable.
- **SDL uses its ARM NEON and SIMD routines for 2D drawing** (suggested
  by the Freeciv port). SDL 2.26 has them for see-through blits, filling
  rectangles and two pixel conversions, but only switched them on for
  Linux. They're now on for RISC OS too, with SDL checking the CPU when a
  blit is set up (NEON, else ARMv6 SIMD, else the C code as before).
  They're used for sprites onto surfaces without alpha, such as the
  window surface; onto a surface with its own alpha SDL's C code runs as
  before, because the ARM routines leave that alpha alone. Colours come
  out within half a step of the exact blend (the C code is up to 2 steps
  off). Checked through SDL's API on emulated NEON and SIMD-only CPUs
  (`tests/host-harness/sdl-arm`). On a Pi 4 (`sdlblitbench`, a 1024x768
  frame, ms per frame, average of three interleaved runs each):

  | Scene | Before | After | |
  | --- | --- | --- | --- |
  | tiles (soft-edged map tiles) | 6.20 | 3.83 | 1.62x |
  | units (300 round sprites) | 7.38 | 6.42 | 1.15x |
  | glass (see-through sprites) | 8.57 | 5.31 | 1.61x |
  | fill | 0.79 | 0.77 | same |
  | tiles onto a surface with alpha (C code in both) | 6.15 | 5.92 | 1.04x |
  | copy, no blending (same code in both) | 3.41 | 3.40 | same |

  The routines are pixman's (MIT and zlib):
  `LICENCES.txt` has the notices. riscos-openttd gets them only if it
  configures SDL with `--enable-arm-simd --enable-arm-neon`.
- **Smaller changes:**
  - `sdlblitbench`: how fast SDL draws a 2D game's frame (tiles, sprites,
    see-through sprites, fills), for comparing SDL builds.
  - EGL: a surface whose render size equals the size it's shown at uses
    the ordinary plot, not a scaled one.
  - sdlgltest: `-S WxH`, `-V`/`-N` and key D (desktop-size full screen),
    with Obey files `sdl-scaled`, `sdl-scaled-plot` and `sdl-plain`.
  - Host tests: the SDL GL harness runs both routes (the EGL one against
    a fake VideoOverlay), and the examples harness drives example 2's
    menu.
  - SDL's core has one small hook (`src.video.SDL_video.c.p`) so full
    screen keeps the render size.
  - Khronos's dEQP-EGL tests re-run against this release: 858 pass, 12
    fail (one known pbuffer-copy case), no change from 20.3.5-8. Their
    build needed an include path fix.

## 20.3.5-9: hardware overlays and a scaled render size for EGL

EGL can show a window through the display's video overlay (the
VideoOverlay module on a Raspberry Pi), and a program can render at a
smaller size stretched to fill its window or the screen. Both are opt-in.
(First run on a Pi in 20.3.5-10's testing.)

- Hardware overlays for window surfaces (`EGL_RISCOS_overlay`,
  `EGL_OVERLAY_RISCOS`), with fallbacks to plotting, hidden while a window
  or menu overlaps, back to plotting while paused
  (`eglCheckOverlaysRISCOS`); `EGL$Overlay` lets the user force them on
  or off.
- A render size (`EGL_RENDER_WIDTH_RISCOS`/`_HEIGHT_RISCOS`), stretched by
  the overlay or by the sprite plot.
- Screen banks wait only when a vsync hasn't passed yet;
  `eglSwapWouldWaitRISCOS` says whether a swap would block.
- `ovltest`: Pi tests of the VideoOverlay module itself.

Full notes: [docs/history](docs/history/releases-20.3.5-7-to-9.md#2035-9-hardware-overlays-and-a-scaled-render-size-for-egl).

## 20.3.5-8: EGL follows the Khronos rules, Cortex-A8/A9, a devkit guide

EGL was run against Khronos's dEQP-EGL tests and made to follow the EGL
1.4 rules where it didn't: 858 pass (842 before).

- Depth and stencil belong to surfaces; draw and read surfaces can
  differ; one current context per API; per-thread state and a lock.
- Stricter attribute checks; `EGL_CONFORMANT` is 0 (not certified);
  a Khronos registration of the RISC OS extensions ready in `docs/khronos/`.
- Built for VFPv3, so it runs on Cortex-A8/A9 machines too.
- Every program linked with UnixLib 5.0.1, with the PThreadTicker module.
- The devkit gains a beginner's guide and six example programs.
- GLUT: programs with a menu no longer stop drawing after one frame.

Full notes: [docs/history](docs/history/releases-20.3.5-7-to-9.md#2035-8-egl-follows-the-khronos-rules-cortex-a8a9-a-devkit-guide).

## 20.3.5-7: faster rendering, OpenAL, video textures

Rendering is up to 2.9 times as fast as 20.3.5-6 with the same picture
(Pi 4, glbench, 640x480, ms per frame):

| Scene | 20.3.5-6 | 20.3.5-7 | |
| --- | --- | --- | --- |
| lit cube | 5.38 | 3.11 | 1.7x |
| full-screen bilinear texture | 44.04 | 23.47 | 1.9x |
| 12288 lit triangles | 25.79 | 11.06 | 2.3x |
| GLSL per-pixel shaded cube | 108.91 | 38.05 | 2.9x |
| 4 blended full-screen quads | 28.29 | 20.45 | 1.4x |

- A rebuilt GLSL interpreter (programs decoded once, fragment shaders run
  32 pixels at a time); faster depth testing, texturing, blending and
  common 2D drawing; faster start-up and 13 MB less memory per context.
- Video frames as textures with no copy (EGL images of sprites).
- OpenAL Soft in the devkit.
- SDL: quits properly from the desktop, keeps short mouse clicks, icon
  bar icons for 12-character names, a window scale hint.
- A TaskWindow start says what's wrong instead of failing silently.
- `tests/run-all.sh` runs every host test.

Full notes: [docs/history](docs/history/releases-20.3.5-7-to-9.md#2035-7-faster-rendering-openal-video-textures).

## 20.3.5-6: freeglut, SDL sound

All the GLUT demos run on a Raspberry Pi. The SDL sound driver is tested
on a Linux host; Pi reports on sound are welcome.

- **freeglut 3.8.0 with a native RISC OS back end** (`glut/riscos`,
  `build/build-freeglut.sh`, `patches/freeglut`): `libglut.a` (OpenGL) and
  `libfreeglut-gles.a` (OpenGL ES 1.1/2.0), with `GL/glut.h` and
  `GL/freeglut*.h`. GLUT programs usually build unchanged:
  - GLUT windows are Wimp windows and multitask; subwindows (nested to any
    depth) are EGL work area surfaces inside them;
  - GLUT menus are Wimp menus (Menu opens them, Adjust keeps them open),
    also in the ES build;
  - key releases, special keys (and Shift/Ctrl/Alt on their own), mouse
    motion, entry, the scroll wheel, pointer hiding and warping;
  - single-buffered programs are shown after each display callback and
    while idle or timer callbacks draw;
  - full screen and game mode are borderless windows covering the desktop
    in the current screen mode.
- **Worked port and guide:** freeglut's demos (`!Shapes`, `!One`,
  `!Subwin`, `!Lorenz`, `!Fractals`, `!Resizer`, `!View3D`, `!Keyboard`)
  in the new `riscos-mesa-glut` zip; [docs/porting/glut.md](docs/porting/glut.md).
- **EGL:** work area surfaces in a window now stack in creation order
  (later ones on top), and showing one replots those above it. Before,
  the newest was drawn first, so a surface created inside another was
  hidden by it.
- **SDL2 sound:** a RISC OS audio driver (from riscos-openttd, the shared
  SDL overlay), playing through SharedSoundBuffer/StreamManager so SDL
  programs' sound mixes with other programs'. SDL falls back to its `dsp`
  driver (DigitalRenderer) if the modules aren't there. New `!LoopWave`
  (SDL's loopwave test) in the ports zip.
- **Tests:** the EGL host harness has 265 checks (stacking). Its fake Wimp
  can now click, drag, release, turn the wheel and choose from menus.
  `tests/host-harness/glut/run.sh` drives freeglut's demos (23 checks).

## 20.3.5-5: OpenGL ES, porting aids and porting guides

All tests pass on a Raspberry Pi 4.

- **OpenGL ES 1.1 and 2.0** through the native RISC OS EGL types (Wimp
  window, `EGL_RISCOS_SCREEN_WINDOW`, sprite, pbuffer), and through SDL2
  (`SDL_GL_CONTEXT_PROFILE_ES`, major version 1 or 2).
  - It comes from a small patch that gives OSMesa ES profiles.
  - ES 3.x is refused.
- **EGL:**
  - The initial API is now OpenGL ES, as the spec says. Desktop GL code
    must call `eglBindAPI(EGL_OPENGL_API)` (a change from 20.3.5-4).
  - Every config supports GL, ES 1 and ES 2.
- **Mesa patch:** fragment shaders with no default float precision compile
  (mediump, with a warning), as they did on the Pi's VideoCore compiler.
- **DispmanX compatibility (`libbcm_host`), a porting aid** for existing
  Raspberry Pi 1–3 Khronos code. It isn't the RISC OS API; native EGL
  comes first and is unchanged.
  - DispmanX elements, `EGL_DISPMANX_WINDOW_T`, and empty `libGLESv2` /
    `libvcos` / … so Pi link lines work.
  - Also `eglSaneChooseConfigBRCM` and a minimal `interface/vcos/vcos.h`.
  - **Window mode**, the default in the desktop: the program's "display"
    is a desktop window (640 pixels wide). libEGL plots into it, and the
    library polls the Wimp after each `eglSwapBuffers`, so unchanged Pi
    programs multitask.
  - `<App>$Display` / `DispmanX$Display` choose a size, or `full` for the
    Pi's whole-screen behaviour.
- **The Pi's own examples, rebuilt:** `!HelloTriangle`, `!HelloTriangle2` and
  `!HelloTeapot` (`riscos-mesa-hello_pi` zip).
- **Porting guides** (`docs/porting/`), each with a worked port in `ports/`:
  - Mesa's EGL demos, over a RISC OS back end for eglut: `!EGLGears`,
    `!ES1Gears`, `!ES1Torus`, `!ES2Gears`, `!EGLTri`;
  - the OpenGL ES 2.0 Programming Guide samples (`esUtil_RISCOS.c`; the
    samples are fetched at build time, as they have no licence);
  - SDL 2 GL programs (SDL's `testgl2`, `testgles`, `testgles2`);
  - Raspberry Pi code.

  The Mesa demos and SDL programs are in the new `riscos-mesa-ports` zip.
  `ports/common/riscos_wimpwin.c` is a small Wimp window + loop for your
  own ports.
- **High resolution (EX0 EY0, 180 dpi) desktops:**
  - SDL2 windows are shown 2x, with the mouse scaled to match.
    `SDL$WindowScale` overrides this.
  - EGL window and full screen sprites now match the screen's dpi. They
    were doubled and cropped before.
- **SDL2:** each program's task name, icon bar sprite and menu title come
  from its own application directory (`!App`, or the generic application
  sprite).
  - The global `SDL$IconSprite`, which leaked OpenTTD's icon and name into
    other programs, is no longer read.
  - Every desktop SDL program gets an icon bar icon with a Quit menu.
- **Tests:**
  - New `glestest` (ES on the native types) and `dmxtest` (DispmanX, full
    screen and window mode).
  - The host harness has 262 checks and can run whole Wimp programs from a
    script (`portrun.c`).
- **Licences:** patches keep the licence of the files they change. Ports
  keep their own licences (userland BSD, mesa-demos MIT, SDL zlib).

## 20.3.5-4: EGL extensions

- **Display extensions:**
  - `EGL_KHR_surfaceless_context`;
  - fence, reusable and wait syncs;
  - `EGL_EXT_buffer_age`;
  - swap with damage (KHR and EXT);
  - `EGL_KHR_partial_update`;
  - `EGL_KHR_lock_surface` 1–3;
  - `EGL_KHR_context_flush_control`.
- **Client extensions:** `EGL_EXT_client_extensions`, `EGL_EXT_platform_base`
  with `EGL_RISCOS_platform_wimp`,
  `EGL_KHR_client_get_all_proc_addresses` and `EGL_KHR_debug`.
- **Tests:**
  - `egl-damage`: 507 fps with the middle half shown, against 225 fps for
    the whole window, on a Pi 4.
  - The host harness has 206 checks.
- **Docs:** the EGL guide covers every extension, with worked examples.

## 20.3.5-3: EGL 1.4

- **`libEGL.a`: EGL 1.4 over OSMesa.**
  - The native window is a Wimp window handle, or -1 for the whole screen.
  - Pixmaps are sprites; pbuffers are supported.
  - Work area surfaces and `eglRedrawWindowRISCOS` for the Wimp.
- **Full screen:**
  - By default a sprite is plotted after the vsync wait.
  - Rendering straight into screen memory is optional.
  - Screen banks are opt-in (experimental: they tear on the Pi 4).
- **Window surface sprites** are padded to at least 1 MB: small sprites
  froze on the Pi 4.
- **Tests:** `egltest` and its `egl-*` Obey files. The EGL host harness
  runs against a fake Wimp, screen and SpriteOp.
- **Docs:** the programming guide (`docs/EGL-GUIDE.md`), and `LICENCES.txt`
  with every component's licence.

## 20.3.5-2: stack crash fix, faster build, multitasking SDL

- **Build with `-fstack-clash-protection`:**
  - Mesa's big stack frames were jumping past the ELF stack's guard page,
    which caused crashes that looked random.
  - `tools/check-stack-probes.py` checks a binary for this.
- **Flags:** `-O3 -mtune=cortex-a72 -mfpu=vfpv4`, chosen by benchmark on a
  Pi 4 (NEON gave nothing).
- **SDL driver multitasks:** `SDL_Delay`, `SDL_WaitEvent` and windowed
  vsync yield to the desktop.
- **Tools and tests:** `glbench` and a high resolution timer. Zips store
  RISC OS filetypes (`tools/mkrozip.py`).

## 20.3.5: first release

- **Mesa 20.3.5 classic OSMesa** as one static `libOSMesa.a` (OpenGL 2.1,
  GLSL 1.20), plus GLU 9.0.1.
- **SDL 2.26:** an OpenGL context for its RISC OS driver (overlay shared
  with riscos-openttd). GL windows work as desktop windows and full screen.
- **Build:** cross-built with GCCSDK GCC 10; source downloads are SHA-256
  checked.
- **Tested on a Raspberry Pi 4:** a lit 640x480 cube at about 160 fps in a
  desktop window.
