/* LVGL desktop/input integration test. */
#include "libuser_minimal.h"
#include "lvgl_os.h"

#include <stdarg.h>

#define SYS_GUI_INPUT_READ 72
#define SCREEN_W 1024
#define SCREEN_H 768

typedef struct {
    uint32_t type;
    int x;
    int y;
    uint32_t pressed;
} input_event_t;

static int mouse_x = SCREEN_W / 2;
static int mouse_y = SCREEN_H / 2;
static uint32_t mouse_buttons;
static uint32_t key_pending;
static int key_extended;
static int key_shift;
extern void yield(void);

static int read_input(input_event_t *event, int type)
{
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(SYS_GUI_INPUT_READ), "b"(event), "c"(type)
                     : "memory", "cc");
    return ret;
}

static void lvgl_mouse_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    input_event_t event;
    (void)drv;
    if(read_input(&event, 2) == 1) {
        mouse_x = event.x;
        mouse_y = event.y;
        mouse_buttons = event.pressed;
    }
    if(mouse_x < 0) mouse_x = 0;
    if(mouse_y < 0) mouse_y = 0;
    if(mouse_x >= SCREEN_W) mouse_x = SCREEN_W - 1;
    if(mouse_y >= SCREEN_H) mouse_y = SCREEN_H - 1;
    data->point.x = mouse_x;
    data->point.y = mouse_y;
    data->state = (mouse_buttons & 1U) ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
}

/* syscall 72 returns make/break scan codes.  Convert the useful make codes
 * to LVGL's keypad values; printable keys are passed as ASCII. */
static uint32_t scan_to_lv_key(int sc)
{
    switch(sc & 0x7f) {
        case 0x1c: return LV_KEY_ENTER;
        case 0x0f: return LV_KEY_NEXT;
        case 0x0e: return LV_KEY_BACKSPACE;
        case 0x01: return LV_KEY_ESC;
        case 0x48: return LV_KEY_UP;
        case 0x50: return LV_KEY_DOWN;
        case 0x4b: return LV_KEY_LEFT;
        case 0x4d: return LV_KEY_RIGHT;
        case 0x39: return ' ';
        case 0x02: return '1'; case 0x03: return '2'; case 0x04: return '3';
        case 0x05: return '4'; case 0x06: return '5'; case 0x07: return '6';
        case 0x08: return '7'; case 0x09: return '8'; case 0x0a: return '9';
        case 0x0b: return '0';
        case 0x10: return 'q'; case 0x11: return 'w'; case 0x12: return 'e';
        case 0x13: return 'r'; case 0x14: return 't'; case 0x15: return 'y';
        case 0x16: return 'u'; case 0x17: return 'i'; case 0x18: return 'o';
        case 0x19: return 'p'; case 0x1e: return 'a'; case 0x1f: return 's';
        case 0x20: return 'd'; case 0x21: return 'f'; case 0x22: return 'g';
        case 0x23: return 'h'; case 0x24: return 'j'; case 0x25: return 'k';
        case 0x26: return 'l'; case 0x2c: return 'z'; case 0x2d: return 'x';
        case 0x2e: return 'c'; case 0x2f: return 'v'; case 0x30: return 'b';
        case 0x31: return 'n'; case 0x32: return 'm';
        default: return 0;
    }
}

static uint32_t scan_to_ascii(int sc)
{
    uint32_t key = scan_to_lv_key(sc);
    if(key >= 'a' && key <= 'z' && key_shift) key -= ('a' - 'A');
    return key;
}

static uint32_t poll_keyboard_key(void)
{
    input_event_t event;
    if(read_input(&event, 1) == 1 && event.type == 1) {
        /* Break codes are not delivered as a second LVGL press. */
        if(event.x == 0xE0) {
            key_extended = 1;
            return 0;
        }
        if(event.x == 0x2A || event.x == 0x36) {
            key_shift = 1;
            return 0;
        }
        if(event.x == 0xAA || event.x == 0xB6) {
            key_shift = 0;
            return 0;
        }
        if(event.x & 0x80) {
            key_extended = 0;
            return 0;
        }
        if(key_extended) {
            /* Set-1 extended arrows use E0 48/50/4B/4D. */
            if(event.x == 0x48) key_pending = LV_KEY_UP;
            else if(event.x == 0x50) key_pending = LV_KEY_DOWN;
            else if(event.x == 0x4B) key_pending = LV_KEY_LEFT;
            else if(event.x == 0x4D) key_pending = LV_KEY_RIGHT;
            else key_pending = 0;
            key_extended = 0;
        } else {
            key_pending = scan_to_ascii(event.x);
        }
        return key_pending;
    }
    return 0;
}

static void set_status(lv_obj_t *label, const char *text)
{
    lv_label_set_text(label, text);
}

static void app_button_cb(lv_event_t *event)
{
    lv_obj_t *status = (lv_obj_t *)lv_event_get_user_data(event);
    if(lv_event_get_code(event) == LV_EVENT_CLICKED)
        set_status(status, "Ready  |  Application opened");
}

int main(void)
{
    if(lvgl_display_init() != 0) return -1;

    static lv_indev_drv_t mouse_drv;
    lv_indev_drv_init(&mouse_drv);
    mouse_drv.type = LV_INDEV_TYPE_POINTER;
    mouse_drv.read_cb = lvgl_mouse_read;
    lv_indev_t *mouse = lv_indev_drv_register(&mouse_drv);

    /* LVGL does not draw a pointer automatically.  Bind a visible object so
     * the desktop has an on-screen cursor while the pointer is moved. */
    lv_obj_t *cursor = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(cursor);
    lv_obj_clear_flag(cursor, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(cursor, 25, 25);
    lv_obj_t *cursor_h = lv_obj_create(cursor);
    lv_obj_set_size(cursor_h, 25, 2);
    lv_obj_align(cursor_h, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(cursor_h, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(cursor_h, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cursor_h, 0, 0);
    lv_obj_t *cursor_v = lv_obj_create(cursor);
    lv_obj_set_size(cursor_v, 2, 25);
    lv_obj_align(cursor_v, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(cursor_v, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(cursor_v, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cursor_v, 0, 0);
    lv_obj_t *cursor_dot = lv_obj_create(cursor);
    lv_obj_set_size(cursor_dot, 5, 5);
    lv_obj_center(cursor_dot);
    lv_obj_set_style_bg_color(cursor_dot, lv_color_hex(0xFFD24A), 0);
    lv_obj_set_style_bg_opa(cursor_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cursor_dot, 0, 0);
    lv_indev_set_cursor(mouse, cursor);

    lv_group_t *group = lv_group_create();
    lv_group_set_default(group);
    lv_obj_t *screen = lv_scr_act();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x4B7F73), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    lv_obj_t *top = lv_obj_create(screen);
    lv_obj_set_size(top, SCREEN_W, 42);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_color(top, lv_color_hex(0x243B35), 0);
    lv_obj_set_style_bg_opa(top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_t *title = lv_label_create(top);
    lv_label_set_text(title, "Hillson Desktop");
    lv_obj_set_pos(title, 16, 11);
    lv_obj_t *clock = lv_label_create(top);
    lv_label_set_text(clock, "Workspace  |  Online");
    lv_obj_align(clock, LV_ALIGN_RIGHT_MID, -16, 0);

    lv_obj_t *status = lv_label_create(screen);
    lv_label_set_text(status, "Ready  |  Select an application");
    lv_obj_set_pos(status, 28, 650);

    lv_obj_t *files = lv_btn_create(screen);
    lv_obj_set_size(files, 108, 76);
    lv_obj_set_pos(files, 28, 80);
    lv_obj_set_style_bg_color(files, lv_color_hex(0xF2F4EF), 0);
    lv_obj_set_style_bg_opa(files, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(files, lv_color_hex(0x26352F), 0);
    lv_obj_set_style_radius(files, 4, 0);
    lv_obj_add_event_cb(files, app_button_cb, LV_EVENT_CLICKED, status);
    lv_group_add_obj(group, files);
    lv_obj_t *files_label = lv_label_create(files);
    lv_label_set_text(files_label, "Files");
    lv_obj_center(files_label);

    lv_obj_t *terminal = lv_btn_create(screen);
    lv_obj_set_size(terminal, 108, 76);
    lv_obj_set_pos(terminal, 28, 174);
    lv_obj_set_style_bg_color(terminal, lv_color_hex(0xE4ECE8), 0);
    lv_obj_set_style_bg_opa(terminal, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(terminal, lv_color_hex(0x26352F), 0);
    lv_obj_set_style_radius(terminal, 4, 0);
    lv_obj_add_event_cb(terminal, app_button_cb, LV_EVENT_CLICKED, status);
    lv_group_add_obj(group, terminal);
    lv_obj_t *terminal_label = lv_label_create(terminal);
    lv_label_set_text(terminal_label, "Terminal");
    lv_obj_center(terminal_label);

    lv_obj_t *window = lv_obj_create(screen);
    lv_obj_set_size(window, 560, 330);
    lv_obj_align(window, LV_ALIGN_CENTER, 80, -10);
    lv_obj_set_style_bg_color(window, lv_color_hex(0xF3F5F1), 0);
    lv_obj_set_style_bg_opa(window, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(window, lv_color_hex(0xCAD5CE), 0);
    lv_obj_set_style_border_width(window, 1, 0);
    lv_obj_set_style_radius(window, 5, 0);
    lv_obj_t *window_title = lv_label_create(window);
    lv_label_set_text(window_title, "Welcome");
    lv_obj_set_style_text_color(window_title, lv_color_hex(0x25352E), 0);
    lv_obj_set_pos(window_title, 24, 20);
    lv_obj_t *welcome = lv_label_create(window);
    lv_label_set_text(welcome, "HillsonOS Desktop\n\nSelect an application from the left side.");
    lv_obj_set_style_text_color(welcome, lv_color_hex(0x35463E), 0);
    lv_obj_set_pos(welcome, 24, 66);

    lv_obj_t *taskbar = lv_obj_create(screen);
    lv_obj_set_size(taskbar, SCREEN_W, 70);
    lv_obj_set_pos(taskbar, 0, SCREEN_H - 70);
    lv_obj_set_style_bg_color(taskbar, lv_color_hex(0x243B35), 0);
    lv_obj_set_style_bg_opa(taskbar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(taskbar, 0, 0);
    lv_obj_t *menu = lv_btn_create(taskbar);
    lv_obj_set_size(menu, 120, 46);
    lv_obj_set_pos(menu, 16, 12);
    lv_obj_set_style_bg_color(menu, lv_color_hex(0xE7F0EA), 0);
    lv_obj_set_style_bg_opa(menu, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(menu, lv_color_hex(0x243B35), 0);
    lv_obj_set_style_radius(menu, 4, 0);
    lv_group_add_obj(group, menu);
    lv_obj_t *menu_label = lv_label_create(menu);
    lv_label_set_text(menu_label, "Menu");
    lv_obj_center(menu_label);
    lv_obj_t *hint = lv_label_create(taskbar);
    lv_label_set_text(hint, "HillsonOS  |  Workspace 1");
    lv_obj_align(hint, LV_ALIGN_RIGHT_MID, -18, 0);

    lv_group_focus_obj(files);
    log_append("[LVGL] Desktop ready: mouse and keyboard enabled");
    for(;;) {
        yield();
        uint32_t key = poll_keyboard_key();
        if(key == LV_KEY_NEXT || key == LV_KEY_RIGHT || key == LV_KEY_DOWN)
            lv_group_focus_next(group);
        else if(key == LV_KEY_PREV || key == LV_KEY_LEFT || key == LV_KEY_UP)
            lv_group_focus_prev(group);
        else if(key == LV_KEY_ENTER) {
            lv_obj_t *focused = lv_group_get_focused(group);
            if(focused) lv_event_send(focused, LV_EVENT_CLICKED, NULL);
        } else if(key == LV_KEY_ESC) {
            lv_label_set_text(status, "Desktop  |  No window to close");
        }
        /* The kernel desktop loop has its own polling clock. LVGL does not,
         * so advance its timer before dispatching indev and display timers. */
        lv_tick_inc(5);
        lv_timer_handler();
    }
    return 0;
}
