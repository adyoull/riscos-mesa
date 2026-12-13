#include <stdarg.h>
#include <strings.h>
/*
 * wimp-events.c - host test of the SDL RISC OS driver's Wimp event
 * handling (SDL_riscosevents.c): quitting from the desktop
 * (Message_PreQuit, Message_Quit), the close icon, the icon bar menu, the
 * keys handed to the Wimp, and key presses and auto-repeat read from the
 * keyboard (OS_Byte 121/129, delay and rate from OS_Byte 196), the mouse,
 * the pointer kept off the screen's bottom over a full window (so the
 * icon bar doesn't come forward over a full screen game), the input focus
 * as SDL's keyboard focus, SDL_WarpMouseInWindow and relative mouse mode,
 * and files dropped on the program (Message_DataLoad).
 *
 * The driver file is compiled in here (#include), so its static functions
 * can be given Wimp_Poll blocks directly. The SWIs it calls are recorded by
 * a fake _kernel_swi, and the SDL functions it calls are small stubs that
 * record what was sent. See run.sh. Part of riscos-mesa, MIT licence.
 */
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <sys/mman.h>

/* The driver calls exit() when Message_Quit arrives and the program won't
   quit: catch it here instead. */
static jmp_buf exit_jump;
static int exit_called, exit_status;
static void test_exit(int status)
{
    exit_called = 1;
    exit_status = status;
    longjmp(exit_jump, 1);
}
#define exit test_exit
#include "SDL_riscosevents.c"
#undef exit

/* ---- what the driver did ---- */

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MAX_CALLS 64
static struct { int swi; _kernel_swi_regs in; RISCOS_Message message; } calls[MAX_CALLS];
static int ncalls;
static int n_sdl_quit, n_app_terminating, n_close_events, n_sdl_Quit;
static SDL_Window *close_window;
static Uint32 ticks;

static void reset(void)
{
    ncalls = 0;
    n_sdl_quit = n_app_terminating = n_close_events = n_sdl_Quit = 0;
    close_window = NULL;
    exit_called = 0;
    SDL_zero(riscos_quit);
}

/* The calls made to one SWI since reset(), and the last one's registers */
static int calls_to(int swi, _kernel_swi_regs *last, RISCOS_Message *message)
{
    int i, n = 0;
    for (i = 0; i < ncalls; i++) {
        if (calls[i].swi == swi) {
            n++;
            if (last) *last = calls[i].in;
            if (message) *message = calls[i].message;
        }
    }
    return n;
}

/* ---- fake RISC OS ---- */

#define WINDOW_H 0x1234
static int fake_ptr_on, fake_ptr[2], fake_ptr_icon = -1;     /* -1: the work area */
static int fake_vis_x0 = 100, fake_vis_y1 = 900;            /* the window's visible area */
static unsigned char fake_box[9];                           /* the last OS_Word 21,1 block */
static int n_pointer_set;                                   /* OS_Word 21,3 calls */

_kernel_oserror *_kernel_swi(int no, _kernel_swi_regs *in, _kernel_swi_regs *out)
{
    if (ncalls < MAX_CALLS) {
        calls[ncalls].swi = no;
        calls[ncalls].in = *in;
        if (no == Wimp_SendMessage)
            memcpy(&calls[ncalls].message, (void *)(intptr_t)in->r[1], sizeof(RISCOS_Message));
        ncalls++;
    }
    if (out != in) *out = *in;
    switch (no) {
    case Wimp_Poll:
    case Wimp_PollIdle:
        out->r[0] = 0;          /* a null event */
        break;
    case Wimp_GetPointerInfo:
        memset((void *)(intptr_t)in->r[1], 0, sizeof(RISCOS_Pointer));
        if (fake_ptr_on) {
            RISCOS_Pointer *p = (RISCOS_Pointer *)(intptr_t)in->r[1];
            p->x = fake_ptr[0]; p->y = fake_ptr[1]; p->window = WINDOW_H; p->icon = fake_ptr_icon;
        }
        break;
    case Wimp_GetWindowState:
        memset((char *)(intptr_t)in->r[1] + 4, 0, sizeof(RISCOS_WindowState) - 4);
        if (fake_ptr_on) {
            RISCOS_WindowState *w = (RISCOS_WindowState *)(intptr_t)in->r[1];
            w->open.visible.x0 = fake_vis_x0; w->open.visible.y1 = fake_vis_y1;  /* top left, OS units */
        }
        break;
    case OS_Mouse:
        out->r[0] = fake_ptr[0]; out->r[1] = fake_ptr[1]; out->r[2] = 0;
        break;
    case OS_ReadModeVariable:   /* a 1920x1080 screen, 2 OS units per pixel */
        out->r[2] = in->r[1] == 11 ? 1919 : in->r[1] == 12 ? 1079 : 1;
        break;
    case OS_Word:
        if (in->r[0] == 21 && *(unsigned char *)(intptr_t)in->r[1] == 1)
            memcpy(fake_box, (void *)(intptr_t)in->r[1], sizeof fake_box);
        if (in->r[0] == 21 && *(unsigned char *)(intptr_t)in->r[1] == 3) {   /* move the pointer */
            const unsigned char *b = (const unsigned char *)(intptr_t)in->r[1];
            /* as RISC OS: on a whole pixel (2 OS units here), whatever
               was asked for (the pointer is read back there) */
            fake_ptr[0] = (short)(b[1] | b[2] << 8) & ~1;
            fake_ptr[1] = (short)(b[3] | b[4] << 8) & ~1;
            n_pointer_set++;
        }
        break;
    case OS_ReadMonotonicTime:
        out->r[0] = (int)(ticks / 10);
        break;
    default:
        break;
    }
    return NULL;
}
_kernel_oserror *_kernel_swi_c(int no, _kernel_swi_regs *in, _kernel_swi_regs *out, int *carry)
{
    *carry = 0;
    return _kernel_swi(no, in, out);
}
/* A fake keyboard: the internal key numbers held down, and the
   auto-repeat delay and rate (centiseconds) */
static unsigned char keys_down[256];
static int kb_delay = 50, kb_rate = 8;
int _kernel_osbyte(int op, int x, int y)
{
    int k;
    switch (op) {
    case 121:                   /* scan from key x: the first held, or 255 */
        for (k = x & 0xff; k < 255; k++)
            if (keys_down[k]) return k;
        return 0xff;
    case 129:                   /* negative INKEY: is key (x ^ 0xff) held? */
        if ((y & 0xff) == 0xff)
            return keys_down[(x ^ 0xff) & 0xff] ? 0xffff : 0;
        return 0xff;
    case 196:                   /* R1 = delay, R2 = rate */
        return (kb_delay & 0xff) | (kb_rate & 0xff) << 8;
    default:
        return 0xff;
    }
}

/* ---- SDL, as far as the driver uses it ---- */

static SDL_Mouse mouse;
SDL_Mouse *SDL_GetMouse(void) { return &mouse; }
SDL_Window *SDL_GetMouseFocus_REAL(void) { return NULL; }
void SDL_SetMouseFocus(SDL_Window *w) { (void)w; }
static int motion_x, motion_y, rel_dx, rel_dy, n_rel;
int SDL_SendMouseMotion(SDL_Window *w, SDL_MouseID id, int rel, int x, int y)
{
    if (rel) { rel_dx += x; rel_dy += y; n_rel++; return 0; }
    motion_x = x; motion_y = y; mouse.x = x; mouse.y = y; return 0;
}
static SDL_Window *keyboard_focus = (SDL_Window *)1;        /* "never set" */
void SDL_SetKeyboardFocus(SDL_Window *w) { keyboard_focus = w; }
int SDL_SendMouseButton(SDL_Window *w, SDL_MouseID id, Uint8 s, Uint8 b) { return 0; }
int SDL_SendMouseWheel(SDL_Window *w, SDL_MouseID id, float x, float y, SDL_MouseWheelDirection d) { return 0; }
/* What SDL would make of the key events: SDL marks a press of a key it
   already has down as a repeat */
static int n_press, n_repeat, n_release;
static unsigned char sdl_down[SDL_NUM_SCANCODES];
int SDL_SendKeyboardKey(Uint8 state, SDL_Scancode sc)
{
    if (state == SDL_PRESSED) {
        if (sdl_down[sc]) n_repeat++; else n_press++;
        sdl_down[sc] = 1;
    } else {
        if (sdl_down[sc]) n_release++;
        sdl_down[sc] = 0;
    }
    return 0;
}
int SDL_SendKeyboardText(const char *t) { return 0; }
void SDL_ToggleModState(const SDL_Keymod m, const SDL_bool on) { }
int SDL_GetDisplayBounds_REAL(int i, SDL_Rect *r) { r->x = r->y = 0; r->w = 1920; r->h = 1080; return 0; }
SDL_threadID SDL_ThreadID_REAL(void) { return 1; }
Uint32 SDL_GetTicks_REAL(void) { return ticks; }
size_t SDL_strlcpy_REAL(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }
size_t SDL_strlen_REAL(const char *s) { return strlen(s); }
char *SDL_getenv_REAL(const char *n) { return getenv(n); }
int SDL_atoi_REAL(const char *s) { return atoi(s); }
/* (David Sharp's icon bar menu, 20.3.5-27; and the threads' wait) */
const char *SDL_GetHint_REAL(const char *n) { (void) n; return NULL; }
Uint32 SDL_WasInit_REAL(Uint32 f) { (void) f; return 0; }
char *SDL_strchr_REAL(const char *s, int c) { return strchr(s, c); }
int SDL_strcasecmp_REAL(const char *a, const char *b) { return strcasecmp(a, b); }
int SDL_snprintf_REAL(char *d, size_t n, const char *f, ...)
{
    va_list ap;
    int r;
    va_start(ap, f);
    r = vsnprintf(d, n, f, ap);
    va_end(ap);
    return r;
}
const char *RISCOS_AppDir(void) { return ""; }
void RISCOS_WimpKeepOnScreen(SDL_VideoDevice *v) { (void) v; }
void *SDL_memset_REAL(void *d, int c, size_t n) { return memset(d, c, n); }
void *SDL_memcpy_REAL(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
int SDL_Error_REAL(SDL_errorcode c) { return -1; }
int SDL_SendQuit(void) { n_sdl_quit++; return 1; }
static char dropped[256];
static int n_drop_file, n_drop_complete;
static SDL_Window *drop_window, *drop_complete_window;
static Uint8 dropfile_state = SDL_ENABLE;   /* SDL_EventState(SDL_DROPFILE, ...) */
int SDL_SendDropFile(SDL_Window *w, const char *file)
{
    drop_window = w; n_drop_file++; SDL_strlcpy(dropped, file, sizeof dropped); return 1;
}
int SDL_SendDropComplete(SDL_Window *w) { drop_complete_window = w; n_drop_complete++; return 1; }
Uint8 SDL_EventState_REAL(Uint32 type, int state)
{
    if (type != SDL_DROPFILE) return SDL_ENABLE;
    if (state != SDL_QUERY) dropfile_state = (Uint8)state;
    return dropfile_state;
}
int SDL_SendAppEvent(SDL_EventType t) { if (t == SDL_APP_TERMINATING) n_app_terminating++; return 1; }
int SDL_SendWindowEvent(SDL_Window *w, Uint8 e, int d1, int d2)
{
    if (e == SDL_WINDOWEVENT_CLOSE) { n_close_events++; close_window = w; }
    return 1;
}
/* The event queue: SDL_QUIT / SDL_APP_TERMINATING are queued until the
   program takes them (take_events) */
static SDL_bool queued;
SDL_bool SDL_HasEvent_REAL(Uint32 type) { return queued && (type == SDL_QUIT || type == SDL_APP_TERMINATING); }
void SDL_Quit_REAL(void) { n_sdl_Quit++; }
const char *RISCOS_AppName(void) { return "Test"; }
void RISCOS_ApplyPointerVisibility(_THIS) { }
static int n_update_eigs, n_window_mode_changed, n_desktop_mode_changed, mode_change_order;
void RISCOS_UpdateEigs(_THIS) { n_update_eigs++; }
void RISCOS_DesktopModeChanged(_THIS) { n_desktop_mode_changed++; mode_change_order = mode_change_order * 10 + 1; }
void RISCOS_WindowModeChanged(_THIS) { n_window_mode_changed++; mode_change_order = mode_change_order * 10 + 2; }
void RISCOS_WimpPlotWindow(_THIS, SDL_Window *w, RISCOS_Redraw *r, int more) { }

/* ---- the tests ---- */

#define WINDOW 0x1234
#define ICON 5
#define TASK_MANAGER 0x5a5a
static SDL_VideoDevice device;
static SDL_VideoData vdata;
static SDL_Window window;

static void wimp_event(int reason, RISCOS_PollBlock *event)
{
    RISCOS_WimpHandleEvent(&device, reason, event);
}

static void prequit(int size, int flags)
{
    RISCOS_PollBlock event;
    SDL_zero(event);
    event.message.size = size;
    event.message.sender = TASK_MANAGER;
    event.message.my_ref = 777;
    event.message.action = 8;
    event.message.data[0] = flags;
    wimp_event(18, &event);     /* PreQuit is sent recorded */
}

static void menu_quit(void)
{
    RISCOS_PollBlock event;
    /* the icon bar menu opened (Menu on the icon), then its last item,
       Quit (Info, Help when there is a !Help, the options, Quit) */
    SDL_zero(event);
    event.click.window = -2;
    event.click.icon = vdata.iconbar_icon;
    event.click.buttons = 2;
    wimp_event(6, &event);
    SDL_zero(event);
    event.menu[0] = riscos_menu_count - 1;
    event.menu[1] = -1;
    wimp_event(9, &event);
}

static void close_icon(void)
{
    RISCOS_PollBlock event;
    SDL_zero(event);
    event.window = WINDOW;
    wimp_event(3, &event);
}

static int restarted(void)
{
    _kernel_swi_regs r;
    ncalls = 0;
    RISCOS_RestartShutdown();
    return calls_to(Wimp_ProcessKey, &r, NULL) == 1 && r.r[0] == 0x1FC;
}

static void test_prequit_desktop(void)
{
    _kernel_swi_regs r;
    RISCOS_Message sent;

    /* a short PreQuit (no flag word): a desktop shutdown */
    reset();
    prequit(20, 0);
    CHECK(calls_to(Wimp_SendMessage, &r, &sent) == 1, "PreQuit acknowledged once");
    CHECK(r.r[0] == 19 && r.r[2] == TASK_MANAGER, "acknowledge (19) to the sender (r0 %d, r2 %x)", r.r[0], r.r[2]);
    CHECK(sent.your_ref == 777 && sent.action == 8, "your_ref = my_ref (%d)", sent.your_ref);
    CHECK(n_sdl_quit == 1 && n_app_terminating == 0, "SDL_QUIT posted (%d)", n_sdl_quit);
    CHECK(restarted(), "shutdown restarted with Ctrl-Shift-F12 when the program quits");
    CHECK(!restarted(), "and only once");

    /* with a flag word, bit 0 clear: also a desktop shutdown */
    reset();
    prequit(24, 0);
    CHECK(restarted(), "flags 0: shutdown restarted");
}

static void test_prequit_task_only(void)
{
    reset();
    prequit(24, 1);
    CHECK(calls_to(Wimp_SendMessage, NULL, NULL) == 1, "task-only PreQuit acknowledged");
    CHECK(n_sdl_quit == 1, "SDL_QUIT posted");
    CHECK(!restarted(), "no shutdown restarted when only this task is quit");
}

static void test_prequit_answered_no(void)
{
    /* the user said no, then quit the program another way */
    reset();
    prequit(20, 0);
    menu_quit();
    CHECK(!restarted(), "icon bar Quit after a PreQuit doesn't restart the shutdown");

    reset();
    prequit(20, 0);
    close_icon();
    CHECK(!restarted(), "close icon after a PreQuit doesn't restart the shutdown");

    /* ... or quit it much later */
    reset();
    ticks = 1000;
    prequit(20, 0);
    ticks += RISCOS_SHUTDOWN_ANSWER_MS + 1;
    CHECK(!restarted(), "quitting %d s after the PreQuit doesn't restart the shutdown",
          RISCOS_SHUTDOWN_ANSWER_MS / 1000);
    ticks = 1000;
    prequit(20, 0);
    ticks += RISCOS_SHUTDOWN_ANSWER_MS - 1000;
    CHECK(restarted(), "quitting within the time does");
}

static void test_close_and_menu(void)
{
    reset();
    close_icon();
    CHECK(n_close_events == 1 && close_window == &window, "close icon: SDL_WINDOWEVENT_CLOSE for our window");
    CHECK(n_sdl_quit == 0, "close icon: no SDL_QUIT from the driver (SDL sends it for the last window)");

    reset();
    {
        RISCOS_PollBlock event;
        SDL_zero(event);
        event.window = 0x9999;  /* someone else's window */
        wimp_event(3, &event);
    }
    CHECK(n_close_events == 0, "close request for another window ignored");

    reset();
    menu_quit();
    CHECK(n_sdl_quit == 1 && n_close_events == 0, "icon bar menu Quit: SDL_QUIT");
}

static void test_quit(void)
{
    reset();
    {
        RISCOS_PollBlock event;
        SDL_zero(event);
        event.message.size = 20;
        event.message.sender = TASK_MANAGER;
        event.message.action = 0;
        wimp_event(17, &event);
    }
    CHECK(n_app_terminating == 1 && n_sdl_quit == 1, "Message_Quit: SDL_APP_TERMINATING and SDL_QUIT");
    CHECK(calls_to(Wimp_SendMessage, NULL, NULL) == 0, "Message_Quit not acknowledged");

    /* the program hasn't taken the events yet: no exit */
    queued = SDL_TRUE;
    if (setjmp(exit_jump) == 0)
        RISCOS_PumpEvents(&device);
    CHECK(!exit_called, "no exit while SDL_QUIT is still queued");

    /* it took them and asked for more: the driver quits for it */
    queued = SDL_FALSE;
    if (setjmp(exit_jump) == 0)
        RISCOS_PumpEvents(&device);
    CHECK(exit_called && exit_status == 0 && n_sdl_Quit == 1, "then SDL_Quit and exit(0) (exit %d, SDL_Quit %d)",
          exit_called, n_sdl_Quit);

    /* a PreQuit the Quit follows is not restarted */
    reset();
    prequit(20, 0);
    {
        RISCOS_PollBlock event;
        SDL_zero(event);
        event.message.size = 20;
        event.message.action = 0;
        wimp_event(17, &event);
    }
    CHECK(!restarted(), "no restart after Message_Quit");
}

/* The icon bar icon's sprite name: all 12 characters of the longest names
   (SDL_riscoswimp.h RISCOS_IconSpriteName; Warzone 2100's icon was blank
   when "!Warzone2100" was cut to 11) */
/* Message_ModeChange: the eig factors cached for mouse positions and
   plotting are read again (they change between 90 and 180 dpi modes). */
static void test_mode_change(void)
{
    RISCOS_PollBlock event;
    reset();
    n_update_eigs = n_window_mode_changed = n_desktop_mode_changed = mode_change_order = 0;
    SDL_zero(event);
    event.message.size = 20;
    event.message.action = 0x400C1;
    wimp_event(17, &event);
    CHECK(n_update_eigs == 1, "Message_ModeChange: eig factors read again (%d)", n_update_eigs);
    CHECK(n_desktop_mode_changed == 1, "SDL's desktop display mode read again");
    CHECK(n_window_mode_changed == 1 && mode_change_order == 12,
          "then the window fitted to the new mode (after the desktop mode: %d)", mode_change_order);
    CHECK(n_sdl_quit == 0 && calls_to(Wimp_SendMessage, NULL, NULL) == 0, "and nothing else");
}

/* Message_DataLoad: a file dropped on the window or the icon bar icon is
   acknowledged (Message_DataLoadAck, to the sender, with your_ref set) and
   sent as SDL_DROPFILE then SDL_DROPCOMPLETE, with its RISC OS name. A
   directory or application isn't taken: no acknowledgement, no event. */
static void dataload_on(int window, int filetype, const char *name)
{
    RISCOS_PollBlock event;
    SDL_zero(event);
    event.message.size = 64;
    event.message.sender = 0x1234;
    event.message.my_ref = 77;
    event.message.action = 3;               /* Message_DataLoad */
    event.message.data[0] = window;         /* -2: the icon bar */
    event.message.data[5] = filetype;
    SDL_strlcpy((char *)&event.message.data[6], name, 236);
    wimp_event(18, &event);                 /* User_Message_Recorded */
}

static void dataload(int filetype, const char *name) { dataload_on(-2, filetype, name); }

static void test_dataload(void)
{
    _kernel_swi_regs r;
    RISCOS_Message sent;
    reset();
    n_drop_file = n_drop_complete = 0;
    dataload(0xFFF, "SDFS::RISCOSpi.$.Games.disc/cue");
    CHECK(calls_to(Wimp_SendMessage, &r, &sent) == 1, "DataLoad of a file acknowledged once");
    CHECK(r.r[0] == 17 && r.r[2] == 0x1234, "as User_Message to the sender (%d, %x)", r.r[0], r.r[2]);
    CHECK(sent.action == 4 && sent.your_ref == 77, "Message_DataLoadAck, your_ref = my_ref (%x, %d)",
          sent.action, sent.your_ref);
    CHECK(n_drop_file == 1 && n_drop_complete == 1, "SDL_DROPFILE then SDL_DROPCOMPLETE (%d, %d)",
          n_drop_file, n_drop_complete);
    CHECK(!strcmp(dropped, "SDFS::RISCOSpi.$.Games.disc/cue"), "with the RISC OS name (%s)", dropped);
    CHECK(drop_window == NULL && drop_complete_window == NULL, "on the icon bar: no window");

    reset();
    n_drop_file = n_drop_complete = 0;
    dataload_on(vdata.wimp_window, 0xFFF, "SDFS::RISCOSpi.$.Games.disc2/cue");
    CHECK(calls_to(Wimp_SendMessage, NULL, NULL) == 1 && n_drop_file == 1 && n_drop_complete == 1,
          "DataLoad on the window: acknowledged and dropped");
    CHECK(drop_window == vdata.wimp_sdl_window && drop_complete_window == vdata.wimp_sdl_window,
          "with the window it landed on (%p, %p)", (void *)drop_window, (void *)drop_complete_window);

    reset();
    n_drop_file = n_drop_complete = 0;
    SDL_EventState(SDL_DROPFILE, SDL_DISABLE);
    dataload_on(vdata.wimp_window, 0xFFF, "SDFS::RISCOSpi.$.Games.disc/cue");
    dataload(0xFFF, "SDFS::RISCOSpi.$.Games.disc/cue");
    CHECK(calls_to(Wimp_SendMessage, NULL, NULL) == 0 && n_drop_file == 0 && n_drop_complete == 0,
          "SDL_DROPFILE turned off: not acknowledged, left for others");
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    reset();
    n_drop_file = n_drop_complete = 0;
    dataload(0x1000, "SDFS::RISCOSpi.$.Games");
    dataload(0x2000, "SDFS::RISCOSpi.$.Apps.!Edit");
    CHECK(calls_to(Wimp_SendMessage, NULL, NULL) == 0 && n_drop_file == 0 && n_drop_complete == 0,
          "a directory or application isn't taken");
}

/* A full window (full screen that multitasks) has no title bar: a click on
   it brings it back to the front; an ordinary window isn't moved. */
static void test_full_window_click(void)
{
    RISCOS_PollBlock event;
    _kernel_swi_regs r;
    RISCOS_WindowState sent;
    int wimp_window = vdata.wimp_window;

    reset();
    vdata.wimp_window = WINDOW_H;
    vdata.full_window = SDL_TRUE;
    SDL_zero(event);
    event.click.window = WINDOW_H;
    event.click.buttons = 4;
    wimp_event(6, &event);
    CHECK(calls_to(Wimp_OpenWindow, &r, NULL) == 1, "full window clicked: opened again (%d)",
          calls_to(Wimp_OpenWindow, NULL, NULL));
    memcpy(&sent, (void *)(intptr_t)r.r[1], sizeof sent);
    CHECK(sent.open.behind == -1 && sent.open.window == WINDOW_H, "at the front (behind %d)", sent.open.behind);
    CHECK(vdata.pending_clicks & 4, "and the click still reaches the program");

    reset();
    vdata.full_window = SDL_FALSE;
    vdata.pending_clicks = 0;
    wimp_event(6, &event);
    CHECK(calls_to(Wimp_OpenWindow, NULL, NULL) == 0, "ordinary window clicked: not moved");
    vdata.wimp_window = wimp_window;
    vdata.pending_clicks = 0;
}

static void test_icon_sprite_name(void)
{
    static const char *const names[] = { "!Warzone2100", "!OpenTTD", "application", "!TestGL2" };
    RISCOS_IconCreate icon;
    int i;

    for (i = 0; i < 4; i++) {
        size_t n = strlen(names[i]);
        memset(&icon, 0x55, sizeof(icon));
        RISCOS_IconSpriteName(&icon, names[i]);
        CHECK(memcmp(icon.data, names[i], n) == 0 && (n == 12 || icon.data[n] == 0),
              "sprite name \"%s\" (%zu characters) in full in the icon", names[i], n);
    }
    memset(&icon, 0x55, sizeof(icon));
    RISCOS_IconSpriteName(&icon, "!ThirteenChrs");
    CHECK(memcmp(icon.data, "!ThirteenChr", 12) == 0 && icon.box.x0 == 0x55555555,
          "a longer name is cut at 12, not past the data field");
}

static void test_keys(void)
{
    static const int wimp_keys[] = { 0x1CC, 0x1DC, 0x1EC, 0x1FC };
    int i;
    for (i = 0; i < 4; i++) {
        RISCOS_PollBlock event;
        _kernel_swi_regs r;
        reset();
        SDL_zero(event);
        event.key.caret.window = WINDOW;
        event.key.code = wimp_keys[i];
        wimp_event(8, &event);
        CHECK(calls_to(Wimp_ProcessKey, &r, NULL) == 1 && r.r[0] == wimp_keys[i],
              "key &%X passed on to the Wimp", wimp_keys[i]);
    }
}

/* Key presses read from the keyboard: one SDL_KEYDOWN per press, then
   repeats after the keyboard's delay and at its rate, as the desktop
   gives them (reported by the fheroes2 port: every poll gave a repeat). */
static void kb_poll_until(Uint32 end)
{
    for (; ticks <= end; ticks += 16)
        RISCOS_PollKeyboard(&device);
}
static void kb_reset(void)
{
    int i;
    memset(keys_down, 0, sizeof keys_down);
    RISCOS_PollKeyboard(&device);             /* release everything */
    n_press = n_repeat = n_release = 0;
    for (i = 0; i < RISCOS_MAX_KEYS_PRESSED; i++)
        vdata.key_pressed[i] = 255;
    vdata.repeat_key = 255;
    memset(sdl_down, 0, sizeof sdl_down);
}
static void test_keyboard(void)
{
    vdata.has_caret = SDL_TRUE;
    vdata.repeat_key = 255;
    memset(vdata.key_pressed, 255, sizeof vdata.key_pressed);
    kb_delay = 50; kb_rate = 8;
    ticks = 1000;

    /* a tap: 400 ms, shorter than the 500 ms delay */
    kb_reset();
    keys_down[112] = 1;                        /* Escape */
    kb_poll_until(1400);
    keys_down[112] = 0;
    kb_poll_until(1432);
    CHECK(n_press == 1 && n_repeat == 0 && n_release == 1,
          "a 400 ms tap: 1 press, 0 repeats, 1 release (%d, %d, %d)", n_press, n_repeat, n_release);

    /* held for 1 s: repeats from 500 ms, every 80 ms */
    kb_reset();
    ticks = 2000;
    keys_down[57] = 1;                         /* up arrow */
    kb_poll_until(2992);
    CHECK(n_press == 1 && n_repeat == 7, "held 1 s, delay 50, rate 8: 1 press, 7 repeats (%d, %d)",
          n_press, n_repeat);
    keys_down[57] = 0;
    kb_poll_until(3100);
    CHECK(n_release == 1, "released once (%d)", n_release);

    /* no auto-repeat (*FX 11,0) */
    kb_reset();
    kb_delay = 0;
    ticks = 4000;
    keys_down[57] = 1;
    kb_poll_until(5500);
    CHECK(n_press == 1 && n_repeat == 0, "*FX 11,0: no repeats (%d, %d)", n_press, n_repeat);
    kb_delay = 50;

    /* two keys: only the newest repeats; releasing it stops the repeats */
    kb_reset();
    ticks = 6000;
    keys_down[57] = 1;
    kb_poll_until(6200);
    keys_down[41] = 1;                         /* down arrow */
    kb_poll_until(6900);
    CHECK(n_press == 2 && n_repeat == 3 && vdata.repeat_key == 41,
          "second key held 700 ms: 2 presses, 3 repeats of the second (%d, %d, key %d)",
          n_press, n_repeat, vdata.repeat_key);
    keys_down[41] = 0;
    n_repeat = 0;
    kb_poll_until(8000);
    CHECK(n_repeat == 0 && n_release == 1, "after releasing it: no repeats, 1 release (%d, %d)",
          n_repeat, n_release);

    /* a slow frame gives one repeat, not a burst */
    kb_reset();
    ticks = 9000;
    keys_down[57] = 1;
    RISCOS_PollKeyboard(&device);
    ticks = 11000;
    RISCOS_PollKeyboard(&device);
    CHECK(n_press == 1 && n_repeat == 1, "a 2 s gap between polls: 1 repeat (%d)", n_repeat);
    ticks += 16;
    RISCOS_PollKeyboard(&device);
    CHECK(n_repeat == 1, "and the next comes a rate period later (%d)", n_repeat);

    /* losing the input focus releases the key and stops the repeats */
    vdata.has_caret = SDL_FALSE;
    RISCOS_PollKeyboard(&device);
    CHECK(n_release == 1 && vdata.repeat_key == 255, "focus lost: released (%d)", n_release);
    vdata.has_caret = SDL_TRUE;
    kb_reset();
}

/* Pointer positions: screen pixels -> SDL pixels, with a 2x window scale
   and with a GL render size (SDL_RISCOS_GL_RENDER_SIZE) stretched over the
   window or the screen. */
static void test_mouse(void)
{
    SDL_WindowData wd;
    memset(&wd, 0, sizeof wd);
    fake_ptr_on = 1;
    vdata.xeig = vdata.yeig = 1;
    mouse.x = mouse.y = -1;
    /* rows run down from the visible area's top, y1 = 900, which is
       exclusive: pixel row r is OS units 900-2(r+1) to 900-2r-1 */
    fake_ptr[0] = 100 + 2 * 160; fake_ptr[1] = 900 - 2 * 120 - 1;   /* pixel 160,120 in */
    RISCOS_PollMouse(&device);
    CHECK(motion_x == 160 && motion_y == 120, "1:1 window: pixel 160,120 (%d,%d)", motion_x, motion_y);
    vdata.wscale_x = vdata.wscale_y = 2;
    RISCOS_PollMouse(&device);
    CHECK(motion_x == 80 && motion_y == 60, "2x window: 80,60 (%d,%d)", motion_x, motion_y);
    vdata.wscale_x = vdata.wscale_y = 1;
    /* the top row and the top left pixel are reachable (y1 is exclusive) */
    fake_ptr[0] = 100; fake_ptr[1] = 899;
    RISCOS_PollMouse(&device);
    CHECK(mouse.x == 0 && mouse.y == 0, "top left OS unit: pixel 0,0 (%d,%d)", mouse.x, mouse.y);
    fake_ptr[1] = 898;
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 0, "the row's lower OS unit: still row 0 (%d)", mouse.y);
    fake_ptr[1] = 897;
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 1, "next unit down: row 1 (%d)", mouse.y);
    /* over the title bar (the Wimp gives our window, icon -3): not ours */
    fake_ptr_icon = -3; fake_ptr[1] = 920;
    motion_x = motion_y = -7;
    RISCOS_PollMouse(&device);
    CHECK(motion_x == -7 && !vdata.pointer_in, "title bar: no motion, pointer not in the window");
    fake_ptr_icon = -1;
    fake_ptr[0] = 100 + 2 * 160; fake_ptr[1] = 900 - 2 * 120 - 1;
    RISCOS_PollMouse(&device);
    CHECK(vdata.pointer_in && mouse.x == 160 && mouse.y == 120, "back in the work area (%d,%d)", mouse.x, mouse.y);
    vdata.wscale_x = vdata.wscale_y = 1;
    window.driverdata = &wd;
    wd.render_w = 160; wd.render_h = 60; wd.disp_w = 320; wd.disp_h = 240;
    window.w = 160; window.h = 60;
    RISCOS_PollMouse(&device);
    CHECK(motion_x == 80 && motion_y == 30, "render size 160x60 in a 320x240 window: 80,30 (%d,%d)", motion_x, motion_y);
    fake_ptr[0] = 100 + 2 * 319; fake_ptr[1] = 900 - 2 * 239 - 2;   /* bottom right */
    RISCOS_PollMouse(&device);
    CHECK(motion_x == 159 && motion_y == 59, "bottom right corner: 159,59 (%d,%d)", motion_x, motion_y);
    /* a GL window on the EGL path, in a window: the same rows */
    wd.gl_egl = 1;
    fake_ptr[0] = 100; fake_ptr[1] = 898;
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 0, "EGL path, window: top row's lower OS unit is row 0 (%d)", mouse.y);
    wd.gl_egl = 0;
    /* full screen (1920x1080), a GL window rendering at 960x540 */
    vdata.wimp_window = 0;
    device.windows = &window;
    wd.gl_egl = 1;
    window.w = 960; window.h = 540;
    fake_ptr[0] = 2 * 1000; fake_ptr[1] = 2 * (1080 - 1 - 500);      /* pixel 1000,500 */
    RISCOS_PollMouse(&device);
    CHECK(motion_x == 500 && motion_y == 250, "full screen, render 960x540: 500,250 (%d,%d)", motion_x, motion_y);
    vdata.wimp_window = WINDOW;
    device.windows = NULL;
    window.driverdata = NULL;
    window.w = 320; window.h = 240;
    fake_ptr_on = 0;
}

/* The mouse's bounding box written last: bottom and top (OS units) */
static int box_bottom(void) { return (short)(fake_box[3] | fake_box[4] << 8); }
static int box_right(void) { return (short)(fake_box[5] | fake_box[6] << 8); }
static int box_top(void) { return (short)(fake_box[7] | fake_box[8] << 8); }

/* Over a full window the pointer is kept 2 pixels above the screen's
   bottom (the icon bar's auto-front would bring it over the game), the
   box's bottom edge counts as the bottom row, and the whole screen comes
   back when the pointer leaves, the window goes, or the mode changes. */
static void test_pointer_box(void)
{
    RISCOS_PollBlock event;
    int words;

    fake_ptr_on = 1;
    vdata.xeig = vdata.yeig = 1;
    vdata.wimp_window = WINDOW_H;
    vdata.full_window = SDL_TRUE;
    fake_vis_x0 = 0; fake_vis_y1 = 2160;            /* the whole 1920x1080 screen */
    window.w = 1920; window.h = 1080;
    memset(fake_box, 0, sizeof fake_box);

    reset();
    fake_ptr[0] = 1000; fake_ptr[1] = 1000;
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 1 && box_bottom() == 4, "full window: box bottom 2 pixels up (%d)", box_bottom());
    CHECK(box_right() == 3839 && box_top() == 2159, "the rest the whole screen (%d, %d)", box_right(), box_top());
    reset();
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 0, "written once, not every poll");
    fake_ptr[1] = 4;                                /* the box's bottom edge */
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 1079, "the box's bottom edge is the bottom row (%d)", mouse.y);
    fake_ptr[1] = 5;                                /* the same pixel row */
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 1079, "the rest of that pixel row too (%d)", mouse.y);
    fake_ptr[1] = 6;
    RISCOS_PollMouse(&device);
    CHECK(mouse.y == 1076, "the row above it as it is (%d)", mouse.y);

    /* the pointer over something else (a menu, an error box): the whole screen */
    reset();
    fake_ptr_icon = -3;
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 1 && box_bottom() == 0, "pointer elsewhere: the whole screen (%d)", box_bottom());
    fake_ptr_icon = -1;
    reset();
    RISCOS_PollMouse(&device);
    CHECK(box_bottom() == 4, "back over the window: raised again (%d)", box_bottom());

    /* a mode change resets the box: the next poll raises it again */
    reset();
    SDL_zero(event);
    event.message.size = 20;
    event.message.action = 0x400C1;
    wimp_event(17, &event);
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 1 && box_bottom() == 4, "after a mode change: raised again");

    /* the window going (or the program quitting) gives the whole screen back */
    reset();
    RISCOS_KeepPointerOffBottom(&device, SDL_FALSE);
    CHECK(calls_to(OS_Word, NULL, NULL) == 1 && box_bottom() == 0, "window gone: the whole screen");
    reset();
    RISCOS_KeepPointerOffBottom(&device, SDL_FALSE);
    CHECK(calls_to(OS_Word, NULL, NULL) == 0, "and not written again");

    /* an ordinary window: the pointer is never boxed in */
    reset();
    vdata.full_window = SDL_FALSE;
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 0, "ordinary window: no box");

    /* SDL$PointerMargin 0 turns it off (read once, at the first use: so
       last, with a fresh margin) */
    riscos_box_margin = -1;
    setenv("SDL$PointerMargin", "0", 1);
    vdata.full_window = SDL_TRUE;
    reset();
    RISCOS_PollMouse(&device);
    CHECK(calls_to(OS_Word, NULL, NULL) == 0, "SDL$PointerMargin 0: no box");
    unsetenv("SDL$PointerMargin");
    riscos_box_margin = -1;

    vdata.full_window = SDL_FALSE;
    vdata.wimp_window = WINDOW;
    fake_vis_x0 = 100; fake_vis_y1 = 900;
    window.w = 320; window.h = 240;
    fake_ptr_on = 0;
}

/* The Wimp's input focus is SDL's keyboard focus: SDL sends FOCUS_GAINED /
   FOCUS_LOST from it (ClassiCube's pause menu waited for it for ever). */
static void test_focus(void)
{
    RISCOS_PollBlock event;
    SDL_zero(event);
    event.caret.window = WINDOW;
    wimp_event(12, &event);
    CHECK(keyboard_focus == &window && vdata.has_caret, "Gain_Caret: keyboard focus on our window");
    wimp_event(11, &event);
    CHECK(keyboard_focus == NULL && !vdata.has_caret, "Lose_Caret: no keyboard focus");
    event.caret.window = 0x9999;
    keyboard_focus = (SDL_Window *)1;
    wimp_event(12, &event);
    CHECK(keyboard_focus == (SDL_Window *)1, "another window's caret: left alone");
    vdata.has_caret = SDL_TRUE;
}

/* SDL_WarpMouseInWindow puts the pointer where the next poll reads back the
   same pixel, through a window scale or a stretched render size; relative
   mode reports movement from the window's middle and puts it back there. */
static void test_warp_and_relative(void)
{
    SDL_WindowData wd;
    int x, y, ok;

    memset(&wd, 0, sizeof wd);
    fake_ptr_on = 1;
    vdata.xeig = vdata.yeig = 1;
    vdata.has_caret = SDL_TRUE;
    RISCOS_WarpPointer(&device, &window, 160, 120);
    CHECK(n_pointer_set == 1 && fake_ptr[0] == 100 + 2 * 160 && fake_ptr[1] == ((899 - 2 * 120) & ~1),
          "warp to 160,120 in a 1:1 window: OS_Word 21,3 to %d,%d", fake_ptr[0], fake_ptr[1]);
    mouse.x = mouse.y = -1;
    RISCOS_PollMouse(&device);
    CHECK(mouse.x == 160 && mouse.y == 120, "and read back as 160,120 (%d,%d)", mouse.x, mouse.y);

    /* a 2x window scale, and a render size stretched 2 x 4: every pixel
       goes there and back */
    vdata.wscale_x = vdata.wscale_y = 2;
    for (ok = 1, y = 0; y < window.h; y += 7)
        for (x = 0; x < window.w; x += 5) {
            RISCOS_WarpPointer(&device, &window, x, y);
            RISCOS_PollMouse(&device);
            if (mouse.x != x || mouse.y != y) ok = 0;
        }
    CHECK(ok, "2x window: every pixel warped to reads back the same");
    vdata.wscale_x = vdata.wscale_y = 1;
    window.driverdata = &wd;
    wd.render_w = 160; wd.render_h = 60; wd.disp_w = 320; wd.disp_h = 240;
    window.w = 160; window.h = 60;
    for (ok = 1, y = 0; y < window.h; y++)
        for (x = 0; x < window.w; x++) {
            RISCOS_WarpPointer(&device, &window, x, y);
            RISCOS_PollMouse(&device);
            if (mouse.x != x || mouse.y != y) ok = 0;
        }
    CHECK(ok, "render size 160x60 over 320x240: every pixel warped to reads back the same");

    /* relative mode, 1:1: 10 pixels right and 5 down, then back to the middle */
    window.driverdata = NULL;
    window.w = 320; window.h = 240;
    vdata.relative_mouse = SDL_TRUE;
    vdata.rel_discard = SDL_TRUE;       /* (as SDL_SetRelativeMouseMode leaves it) */
    RISCOS_CentrePointer(&device, &window);
    {
        int cx = fake_ptr[0], cy = fake_ptr[1];
        CHECK((cx & 1) == 0 && (cy & 1) == 0, "relative mode: centred on a whole pixel (%d,%d)", cx, cy);
        /* the first reading isn't a move (David Sharp: the view turned at
           the start of play) */
        n_rel = 0;
        fake_ptr[0] += 300; fake_ptr[1] -= 100;
        RISCOS_PollMouse(&device);
        CHECK(n_rel == 0 && fake_ptr[0] == cx && fake_ptr[1] == cy,
              "the first reading: not a move, the pointer put back in the middle");
        rel_dx = rel_dy = n_rel = 0;
        motion_x = -7;
        fake_ptr[0] += 20; fake_ptr[1] -= 10;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == 10 && rel_dy == 5 && motion_x == -7, "relative: 10 right, 5 down, no absolute motion (%d,%d)",
              rel_dx, rel_dy);
        CHECK(fake_ptr[0] == cx && fake_ptr[1] == cy, "and the pointer put back in the middle");
        n_rel = 0;
        RISCOS_PollMouse(&device);
        CHECK(n_rel == 0, "no movement: nothing sent");
        /* far outside the window between two polls: still ours */
        fake_ptr[0] = cx + 2000;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == 1010 && vdata.pointer_in, "a big move out of the window: still reported (%d)", rel_dx);

        /* stretched 2x: a screen pixel is still one, as at 1:1: the render
           size doesn't change how fast the view turns (David Sharp) */
        window.driverdata = &wd;
        window.w = 160; window.h = 120;
        wd.render_w = 160; wd.render_h = 120;
        RISCOS_CentrePointer(&device, &window);
        cx = fake_ptr[0];
        rel_dx = 0;
        fake_ptr[0] = cx + 2;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == 1, "stretched 2x: 1 screen pixel moved, 1 reported (%d)", rel_dx);
        fake_ptr[0] = cx + 1;           /* (half a pixel: carried over) */
        rel_dx = 0;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == 0, "half a pixel: not yet (%d)", rel_dx);
        fake_ptr[0] = cx + 1;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == 1, "the other half makes one (%d)", rel_dx);

        /* another task has the input focus: the pointer is left alone */
        vdata.has_caret = SDL_FALSE;
        n_rel = 0; n_pointer_set = 0;
        fake_ptr[0] = cx + 40;
        RISCOS_PollMouse(&device);
        CHECK(n_rel == 0 && n_pointer_set == 0, "without the input focus: no relative motion, pointer not moved");
        vdata.has_caret = SDL_TRUE;
        fake_ptr[0] = cx + 600;         /* wherever the desktop left it */
        RISCOS_PollMouse(&device);
        CHECK(n_rel == 0 && fake_ptr[0] == cx, "the focus back: where the pointer was isn't a move, it's centred");

        /* full screen: the same, from the screen's middle */
        vdata.wimp_window = 0;
        device.windows = &window;
        window.driverdata = NULL;
        window.w = 1920; window.h = 1080;
        RISCOS_CentrePointer(&device, &window);
        CHECK(fake_ptr[0] == 1920 && fake_ptr[1] == 1078, "full screen: centred on a whole pixel at %d,%d",
              fake_ptr[0], fake_ptr[1]);
        n_rel = 0;
        RISCOS_PollMouse(&device);
        RISCOS_PollMouse(&device);
        CHECK(n_rel == 0, "the mouse still: no drift (%d moves)", n_rel);
        rel_dx = rel_dy = 0;
        fake_ptr[0] -= 6; fake_ptr[1] += 8;
        RISCOS_PollMouse(&device);
        CHECK(rel_dx == -3 && rel_dy == -4, "full screen: 3 left, 4 up (%d,%d)", rel_dx, rel_dy);
        vdata.wimp_window = WINDOW;
        device.windows = NULL;
    }
    vdata.relative_mouse = SDL_FALSE;
    window.driverdata = NULL;
    window.w = 320; window.h = 240;
    fake_ptr_on = 0;
}

static void *run(void *arg)
{
    (void)arg;
    device.driverdata = &vdata;
    vdata.wimp_task = 0x4000;
    vdata.wimp_window = WINDOW;
    vdata.wimp_sdl_window = &window;
    vdata.iconbar_icon = ICON;
    vdata.main_thread = 1;
    vdata.wscale_x = vdata.wscale_y = 1;
    window.w = 320;
    window.h = 240;

    test_prequit_desktop();
    test_prequit_task_only();
    test_prequit_answered_no();
    test_close_and_menu();
    test_mode_change();
    test_dataload();
    test_full_window_click();
    test_quit();
    test_keys();
    test_keyboard();
    test_icon_sprite_name();
    test_mouse();
    test_pointer_box();
    test_focus();
    test_warp_and_relative();
    return NULL;
}

int main(void)
{
    /* The driver passes blocks to SWIs as 32-bit addresses: run the tests
       on a stack below 2 GB (built -no-pie, so the statics are low too). */
    pthread_attr_t attr;
    pthread_t t;
    size_t stack_size = 1 << 20;
    void *stack = mmap((void *) 0x60000000, stack_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (stack == MAP_FAILED) { perror("mmap"); return 2; }
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, stack, stack_size);
    pthread_create(&t, &attr, run, NULL);
    pthread_join(t, NULL);

    printf("%d checks, %d failures: %s\n", checks, failures, failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
