#ifndef FAKE_RISCOS_H
#define FAKE_RISCOS_H

#include <kernel.h>

#define FAKE_MAX_WINDOWS 16

typedef struct {
    int w, h, xeig, yeig, log2bpp, flags, line_length;
    unsigned int *mem;          /* room for 3 banks; bank n at mem + (n-1) * w * h */
    int da_size, da_max;        /* screen dynamic area size and limit, bytes */
    int vdu_bank, display_bank;
} fake_screen_t;

typedef struct {
    int handle;
    int x0, y0, x1, y1;     /* visible area, OS units */
    int sx, sy;             /* scroll offsets */
} fake_window_t;

extern fake_screen_t fake_screen;
extern fake_window_t fake_windows[FAKE_MAX_WINDOWS];
extern int fake_vsyncs, fake_update_calls, fake_redraw_calls, fake_plots;
extern unsigned int fake_gcol;          /* ColourTrans_SetGCOL's colour, &BBGGRR */
extern int fake_gcols, fake_fills;      /* ColourTrans_SetGCOL calls, OS_Plot rectangle fills */
/* A clock with a HAL counter (OS_Hardware), for the vsync timing: off
   (-1, OS_Hardware fails) unless a test sets it. Then vsyncs come every
   fake_vsync_us, at multiples of it; OS_Byte 19 moves the clock to the
   next one, and fake_advance_us() moves it on, counting the vsyncs passed. */
extern long long fake_time_us;
extern int fake_vsync_us;
void fake_advance_us(long long us);
extern int fake_sprite_creates;           /* OS_SpriteOp 15 calls */
/* Wimp_ForceRedraw calls and the last rectangle (window, x0, y0, x1, y1) */
extern int fake_force_redraws, fake_force_rect[5];
extern int fake_scaled_plots;          /* OS_SpriteOp 52 */
extern int fake_no_table;
extern int fake_blank_plots;           /* onto 256 colours or fewer with no table: nothing drawn, no error */
extern int fake_plots_16;              /* of 5:6:5 sprites (type 10) */

void fake_set_screen(int w, int h, int trgb, int log2bpp);
/* The lock every fake SWI takes (recursive), for threaded callers. */
void fake_lock(void);
void fake_unlock(void);
fake_window_t *fake_open_window(int handle, int x0, int y0, int x1, int y1, int sx, int sy);
unsigned int fake_screen_pixel(int x, int y_from_top);
unsigned int fake_bank_pixel(int bank, int x, int y_from_top);
void fake_reset_clip(void);
/* Count pixels of value fake_watch_value plotted inside pixel rect
   fake_watch = {x0, y0 (from top), x1, y1} (exclusive). */
extern int fake_watch[4], fake_watch_value, fake_watch_hits;

/* A scripted Wimp task (Wimp_Initialise/CreateWindow/OpenWindow/Poll...).
   Wimp_Poll first returns one Redraw_Window_Request for the newest window,
   then fake_wimp_nulls Null_Reason_Codes (when nulls are unmasked), then
   each fake_wimp_script entry {reason, a, b, c}, each followed by a null
   event when nulls are unmasked:
     8 = Key_Pressed (a = RISC OS key code)
     6 = Mouse_Click at pixel a, b of the newest window's visible area
         (from its top left) with buttons c (4 Select, 2 Menu, 1 Adjust);
         the buttons stay held (Wimp_GetPointerInfo) until an FAKE_RELEASE
     2 = Open_Window_Request (a = width | height << 16, OS units, same top left)
     9 = Menu_Selection (a, b, c = item indices, -1 ends)
    17 = User_Message (a = message action, e.g. 0x400C1 ModeChange)
     FAKE_MOVE = pointer to pixel a, b (null event only)
     FAKE_RELEASE = buttons released (null event only)
     FAKE_WHEEL = scroll wheel moved by a (null event only)
     FAKE_NULL = a null event
   then Close_Window_Request.
   fake_wimp_hook, if set, is called before each Poll returns (a frame). */
#define FAKE_SCRIPT_MAX 8192
extern int fake_wimp_nulls, fake_wimp_script[FAKE_SCRIPT_MAX][4], fake_wimp_script_len;
extern int fake_wimp_polls, fake_wimp_keys_passed, fake_wimp_tasks;
extern void (*fake_wimp_hook)(int reason);
/* Called for SWIs the fake doesn't know; returns 1 if it handled the SWI
   (setting *e for an error), 0 for "SWI not faked". */
extern int (*fake_swi_hook)(int no, _kernel_swi_regs *r, _kernel_oserror **e);
/* What Wimp_GetWindowState reports as the window in front (-1 = none). */
extern int fake_window_behind;
extern const char *fake_wimp_title;      /* the newest window's indirected title */
extern int fake_wimp_desktop;           /* Wimp_ReadSysInfo 0 reports a desktop */
#define FAKE_MOVE    100
#define FAKE_RELEASE 101
#define FAKE_WHEEL   102
#define FAKE_NULL    103
/* The pointer (OS units, buttons), the wheel count, menus opened,
   OS_Byte 106 calls (pointer on/off) and the internal keys held down
   (OS_Byte 121) */
extern int fake_pointer[3], fake_wheel, fake_menus_opened, fake_pointer_shape;
extern int fake_mouse_box[4];   /* OS_Word 21,1: left, bottom, right, top (OS units) */
extern const int *fake_menu;            /* the last Wimp_CreateMenu block */
extern unsigned char fake_keys_down[128];
extern int fake_log_menus;              /* print each menu opened to stderr */

#endif
