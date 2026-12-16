#include "controller_mouse.h"
#include "pc/gfx/gfx_pc.h"
#include "pc/gfx/gfx_window_manager.h"
#include "pc/djui/djui.h"
#include "pc/pc_main.h"
#include "pc/couch_coop/couch_coop.h"

#include <SDL3/SDL.h>

bool mouse_init_ok;

u32 mouse_buttons;
f32 mouse_x;
f32 mouse_y;

u32 mouse_window_buttons;
u32 mouse_window_buttons_pressed;
u32 mouse_window_buttons_released;
f32 mouse_window_x;
f32 mouse_window_y;

u32 mouse_scroll_timestamp;
f32 mouse_scroll_x;
f32 mouse_scroll_y;

bool mouse_relative_enabled;

void controller_mouse_read_window(void) {
    if (!mouse_init_ok) { return; }

    if (couch_coop_is_worker()) {
        struct CouchSlotShm *shm = couch_coop_worker_get_shm();
        if (shm) {
            mouse_window_x = (f32)shm->mouseX - gfx_current_dimensions.x_adjust_4by3;
            mouse_window_y = (f32)shm->mouseY - gfx_current_dimensions.y_adjust_4by3;
            mouse_window_buttons = shm->mouseButtons;
        }
        return;
    }

    mouse_window_buttons = SDL_GetMouseState(&mouse_window_x, &mouse_window_y);
    if (couch_coop_is_active()) {
        uint32_t fullW = 0, fullH = 0;
        gfx_wm_get_full_dimensions(&fullW, &fullH);
        couch_coop_host_forward_mouse(mouse_window_x, mouse_window_y, mouse_window_buttons, fullW, fullH);
    }
    mouse_window_x -= gfx_current_dimensions.x_adjust_4by3;
    mouse_window_y -= gfx_current_dimensions.y_adjust_4by3;
}

void controller_mouse_read_relative(void) {
    if (!mouse_init_ok) { return; }
    if (couch_coop_is_worker()) {
        mouse_buttons = 0;
        mouse_x = 0;
        mouse_y = 0;
        return;
    }

    mouse_buttons = SDL_GetRelativeMouseState(&mouse_x, &mouse_y);

    if (mouse_scroll_y > 0) {
        mouse_buttons |= MWHEELUP;
    } else if (mouse_scroll_y < 0) {
        mouse_buttons |= MWHEELDOWN;
    }
}

void controller_mouse_enter_relative(void) {
    if (couch_coop_is_worker()) { return; }
    if (!mouse_relative_enabled) {
        mouse_relative_enabled = true;
        SDL_SetWindowRelativeMouseMode(gfx_wm_get_window(), true);
    }
}

void controller_mouse_leave_relative(void) {
    if (couch_coop_is_worker()) { return; }
    if (mouse_relative_enabled) {
        mouse_relative_enabled = false;
        SDL_SetWindowRelativeMouseMode(gfx_wm_get_window(), false);
    }
}

void mouse_on_scroll(float x, float y) {
    djui_interactable_on_scroll(x, y);
    mouse_scroll_timestamp = gGlobalTimer;
    mouse_scroll_x += x;
    mouse_scroll_y += y;
}
