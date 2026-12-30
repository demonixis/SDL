/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#include "SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_EMSCRIPTEN

#include <emscripten/html5.h>
#include <emscripten/dom_pk_codes.h>

#include "../../events/SDL_dropevents_c.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"
#include "../../events/SDL_touch_c.h"

#include "SDL_emscriptenevents.h"
#include "SDL_emscriptenvideo.h"

/*
Emscripten PK code to scancode
https://developer.mozilla.org/en-US/docs/Web/API/KeyboardEvent
https://developer.mozilla.org/en-US/docs/Web/API/KeyboardEvent/code
*/
static const SDL_Scancode emscripten_scancode_table[] = {
    /* 0x00 "Unidentified"   */ SDL_SCANCODE_UNKNOWN,
    /* 0x01 "Escape"         */ SDL_SCANCODE_ESCAPE,
    /* 0x02 "Digit0"         */ SDL_SCANCODE_0,
    /* 0x03 "Digit1"         */ SDL_SCANCODE_1,
    /* 0x04 "Digit2"         */ SDL_SCANCODE_2,
    /* 0x05 "Digit3"         */ SDL_SCANCODE_3,
    /* 0x06 "Digit4"         */ SDL_SCANCODE_4,
    /* 0x07 "Digit5"         */ SDL_SCANCODE_5,
    /* 0x08 "Digit6"         */ SDL_SCANCODE_6,
    /* 0x09 "Digit7"         */ SDL_SCANCODE_7,
    /* 0x0A "Digit8"         */ SDL_SCANCODE_8,
    /* 0x0B "Digit9"         */ SDL_SCANCODE_9,
    /* 0x0C "Minus"          */ SDL_SCANCODE_MINUS,
    /* 0x0D "Equal"          */ SDL_SCANCODE_EQUALS,
    /* 0x0E "Backspace"      */ SDL_SCANCODE_BACKSPACE,
    /* 0x0F "Tab"            */ SDL_SCANCODE_TAB,
    /* 0x10 "KeyQ"           */ SDL_SCANCODE_Q,
    /* 0x11 "KeyW"           */ SDL_SCANCODE_W,
    /* 0x12 "KeyE"           */ SDL_SCANCODE_E,
    /* 0x13 "KeyR"           */ SDL_SCANCODE_R,
    /* 0x14 "KeyT"           */ SDL_SCANCODE_T,
    /* 0x15 "KeyY"           */ SDL_SCANCODE_Y,
    /* 0x16 "KeyU"           */ SDL_SCANCODE_U,
    /* 0x17 "KeyI"           */ SDL_SCANCODE_I,
    /* 0x18 "KeyO"           */ SDL_SCANCODE_O,
    /* 0x19 "KeyP"           */ SDL_SCANCODE_P,
    /* 0x1A "BracketLeft"    */ SDL_SCANCODE_LEFTBRACKET,
    /* 0x1B "BracketRight"   */ SDL_SCANCODE_RIGHTBRACKET,
    /* 0x1C "Enter"          */ SDL_SCANCODE_RETURN,
    /* 0x1D "ControlLeft"    */ SDL_SCANCODE_LCTRL,
    /* 0x1E "KeyA"           */ SDL_SCANCODE_A,
    /* 0x1F "KeyS"           */ SDL_SCANCODE_S,
    /* 0x20 "KeyD"           */ SDL_SCANCODE_D,
    /* 0x21 "KeyF"           */ SDL_SCANCODE_F,
    /* 0x22 "KeyG"           */ SDL_SCANCODE_G,
    /* 0x23 "KeyH"           */ SDL_SCANCODE_H,
    /* 0x24 "KeyJ"           */ SDL_SCANCODE_J,
    /* 0x25 "KeyK"           */ SDL_SCANCODE_K,
    /* 0x26 "KeyL"           */ SDL_SCANCODE_L,
    /* 0x27 "Semicolon"      */ SDL_SCANCODE_SEMICOLON,
    /* 0x28 "Quote"          */ SDL_SCANCODE_APOSTROPHE,
    /* 0x29 "Backquote"      */ SDL_SCANCODE_GRAVE,
    /* 0x2A "ShiftLeft"      */ SDL_SCANCODE_LSHIFT,
    /* 0x2B "Backslash"      */ SDL_SCANCODE_BACKSLASH,
    /* 0x2C "KeyZ"           */ SDL_SCANCODE_Z,
    /* 0x2D "KeyX"           */ SDL_SCANCODE_X,
    /* 0x2E "KeyC"           */ SDL_SCANCODE_C,
    /* 0x2F "KeyV"           */ SDL_SCANCODE_V,
    /* 0x30 "KeyB"           */ SDL_SCANCODE_B,
    /* 0x31 "KeyN"           */ SDL_SCANCODE_N,
    /* 0x32 "KeyM"           */ SDL_SCANCODE_M,
    /* 0x33 "Comma"          */ SDL_SCANCODE_COMMA,
    /* 0x34 "Period"         */ SDL_SCANCODE_PERIOD,
    /* 0x35 "Slash"          */ SDL_SCANCODE_SLASH,
    /* 0x36 "ShiftRight"     */ SDL_SCANCODE_RSHIFT,
    /* 0x37 "NumpadMultiply" */ SDL_SCANCODE_KP_MULTIPLY,
    /* 0x38 "AltLeft"        */ SDL_SCANCODE_LALT,
    /* 0x39 "Space"          */ SDL_SCANCODE_SPACE,
    /* 0x3A "CapsLock"       */ SDL_SCANCODE_CAPSLOCK,
    /* 0x3B "F1"             */ SDL_SCANCODE_F1,
    /* 0x3C "F2"             */ SDL_SCANCODE_F2,
    /* 0x3D "F3"             */ SDL_SCANCODE_F3,
    /* 0x3E "F4"             */ SDL_SCANCODE_F4,
    /* 0x3F "F5"             */ SDL_SCANCODE_F5,
    /* 0x40 "F6"             */ SDL_SCANCODE_F6,
    /* 0x41 "F7"             */ SDL_SCANCODE_F7,
    /* 0x42 "F8"             */ SDL_SCANCODE_F8,
    /* 0x43 "F9"             */ SDL_SCANCODE_F9,
    /* 0x44 "F10"            */ SDL_SCANCODE_F10,
    /* 0x45 "Pause"          */ SDL_SCANCODE_PAUSE,
    /* 0x46 "ScrollLock"     */ SDL_SCANCODE_SCROLLLOCK,
    /* 0x47 "Numpad7"        */ SDL_SCANCODE_KP_7,
    /* 0x48 "Numpad8"        */ SDL_SCANCODE_KP_8,
    /* 0x49 "Numpad9"        */ SDL_SCANCODE_KP_9,
    /* 0x4A "NumpadSubtract" */ SDL_SCANCODE_KP_MINUS,
    /* 0x4B "Numpad4"        */ SDL_SCANCODE_KP_4,
    /* 0x4C "Numpad5"        */ SDL_SCANCODE_KP_5,
    /* 0x4D "Numpad6"        */ SDL_SCANCODE_KP_6,
    /* 0x4E "NumpadAdd"      */ SDL_SCANCODE_KP_PLUS,
    /* 0x4F "Numpad1"        */ SDL_SCANCODE_KP_1,
    /* 0x50 "Numpad2"        */ SDL_SCANCODE_KP_2,
    /* 0x51 "Numpad3"        */ SDL_SCANCODE_KP_3,
    /* 0x52 "Numpad0"        */ SDL_SCANCODE_KP_0,
    /* 0x53 "NumpadDecimal"  */ SDL_SCANCODE_KP_PERIOD,
    /* 0x54 "PrintScreen"    */ SDL_SCANCODE_PRINTSCREEN,
    /* 0x55                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x56 "IntlBackslash"  */ SDL_SCANCODE_NONUSBACKSLASH,
    /* 0x57 "F11"            */ SDL_SCANCODE_F11,
    /* 0x58 "F12"            */ SDL_SCANCODE_F12,
    /* 0x59 "NumpadEqual"    */ SDL_SCANCODE_KP_EQUALS,
    /* 0x5A                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x5B                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x5C                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x5D                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x5E                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x5F                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x60                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x61                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x62                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x63                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x64 "F13"            */ SDL_SCANCODE_F13,
    /* 0x65 "F14"            */ SDL_SCANCODE_F14,
    /* 0x66 "F15"            */ SDL_SCANCODE_F15,
    /* 0x67 "F16"            */ SDL_SCANCODE_F16,
    /* 0x68 "F17"            */ SDL_SCANCODE_F17,
    /* 0x69 "F18"            */ SDL_SCANCODE_F18,
    /* 0x6A "F19"            */ SDL_SCANCODE_F19,
    /* 0x6B "F20"            */ SDL_SCANCODE_F20,
    /* 0x6C "F21"            */ SDL_SCANCODE_F21,
    /* 0x6D "F22"            */ SDL_SCANCODE_F22,
    /* 0x6E "F23"            */ SDL_SCANCODE_F23,
    /* 0x6F                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x70 "KanaMode"       */ SDL_SCANCODE_INTERNATIONAL2,
    /* 0x71 "Lang2"          */ SDL_SCANCODE_LANG2,
    /* 0x72 "Lang1"          */ SDL_SCANCODE_LANG1,
    /* 0x73 "IntlRo"         */ SDL_SCANCODE_INTERNATIONAL1,
    /* 0x74                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x75                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x76 "F24"            */ SDL_SCANCODE_F24,
    /* 0x77                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x78                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x79 "Convert"        */ SDL_SCANCODE_INTERNATIONAL4,
    /* 0x7A                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x7B "NonConvert"     */ SDL_SCANCODE_INTERNATIONAL5,
    /* 0x7C                  */ SDL_SCANCODE_UNKNOWN,
    /* 0x7D "IntlYen"        */ SDL_SCANCODE_INTERNATIONAL3,
    /* 0x7E "NumpadComma"    */ SDL_SCANCODE_KP_COMMA
};

static SDL_Scancode Emscripten_MapScanCode(const char *code)
{
    const DOM_PK_CODE_TYPE pk_code = emscripten_compute_dom_pk_code(code);
    if (pk_code < SDL_arraysize(emscripten_scancode_table)) {
        return emscripten_scancode_table[pk_code];
    }

    switch (pk_code) {
    case DOM_PK_PASTE:
        return SDL_SCANCODE_PASTE;
    case DOM_PK_MEDIA_TRACK_PREVIOUS:
        return SDL_SCANCODE_MEDIA_PREVIOUS_TRACK;
    case DOM_PK_CUT:
        return SDL_SCANCODE_CUT;
    case DOM_PK_COPY:
        return SDL_SCANCODE_COPY;
    case DOM_PK_MEDIA_TRACK_NEXT:
        return SDL_SCANCODE_MEDIA_NEXT_TRACK;
    case DOM_PK_NUMPAD_ENTER:
        return SDL_SCANCODE_KP_ENTER;
    case DOM_PK_CONTROL_RIGHT:
        return SDL_SCANCODE_RCTRL;
    case DOM_PK_AUDIO_VOLUME_MUTE:
        return SDL_SCANCODE_MUTE;
    case DOM_PK_MEDIA_PLAY_PAUSE:
        return SDL_SCANCODE_MEDIA_PLAY_PAUSE;
    case DOM_PK_MEDIA_STOP:
        return SDL_SCANCODE_MEDIA_STOP;
    case DOM_PK_EJECT:
        return SDL_SCANCODE_MEDIA_EJECT;
    case DOM_PK_AUDIO_VOLUME_DOWN:
        return SDL_SCANCODE_VOLUMEDOWN;
    case DOM_PK_AUDIO_VOLUME_UP:
        return SDL_SCANCODE_VOLUMEUP;
    case DOM_PK_BROWSER_HOME:
        return SDL_SCANCODE_AC_HOME;
    case DOM_PK_NUMPAD_DIVIDE:
        return SDL_SCANCODE_KP_DIVIDE;
    case DOM_PK_ALT_RIGHT:
        return SDL_SCANCODE_RALT;
    case DOM_PK_HELP:
        return SDL_SCANCODE_HELP;
    case DOM_PK_NUM_LOCK:
        return SDL_SCANCODE_NUMLOCKCLEAR;
    case DOM_PK_HOME:
        return SDL_SCANCODE_HOME;
    case DOM_PK_ARROW_UP:
        return SDL_SCANCODE_UP;
    case DOM_PK_PAGE_UP:
        return SDL_SCANCODE_PAGEUP;
    case DOM_PK_ARROW_LEFT:
        return SDL_SCANCODE_LEFT;
    case DOM_PK_ARROW_RIGHT:
        return SDL_SCANCODE_RIGHT;
    case DOM_PK_END:
        return SDL_SCANCODE_END;
    case DOM_PK_ARROW_DOWN:
        return SDL_SCANCODE_DOWN;
    case DOM_PK_PAGE_DOWN:
        return SDL_SCANCODE_PAGEDOWN;
    case DOM_PK_INSERT:
        return SDL_SCANCODE_INSERT;
    case DOM_PK_DELETE:
        return SDL_SCANCODE_DELETE;
    case DOM_PK_META_LEFT:
        return SDL_SCANCODE_LGUI;
    case DOM_PK_META_RIGHT:
        return SDL_SCANCODE_RGUI;
    case DOM_PK_CONTEXT_MENU:
        return SDL_SCANCODE_APPLICATION;
    case DOM_PK_POWER:
        return SDL_SCANCODE_POWER;
    case DOM_PK_BROWSER_SEARCH:
        return SDL_SCANCODE_AC_SEARCH;
    case DOM_PK_BROWSER_FAVORITES:
        return SDL_SCANCODE_AC_BOOKMARKS;
    case DOM_PK_BROWSER_REFRESH:
        return SDL_SCANCODE_AC_REFRESH;
    case DOM_PK_BROWSER_STOP:
        return SDL_SCANCODE_AC_STOP;
    case DOM_PK_BROWSER_FORWARD:
        return SDL_SCANCODE_AC_FORWARD;
    case DOM_PK_BROWSER_BACK:
        return SDL_SCANCODE_AC_BACK;
    case DOM_PK_MEDIA_SELECT:
        return SDL_SCANCODE_MEDIA_SELECT;
    }

    return SDL_SCANCODE_UNKNOWN;
}

static SDL_Window *Emscripten_GetFocusedWindow(SDL_VideoDevice *device)
{
    SDL_Window *window;
    for (window = device->windows; window; window = window->next) {
        SDL_WindowData *wdata = window->internal;

        const int focused = MAIN_THREAD_EM_ASM_INT({
            var id = UTF8ToString($0);
            try
            {
                var canvas = document.querySelector(id);
                if (canvas) {
                    return canvas === document.activeElement;
                }
            }
            catch (e)
            {
                // querySelector throws if not a valid selector
            }
            return false;
        }, wdata->canvas_id);

        if (focused) {
            break;
        }
    }
    // If the DOM is focused, then at least one canvas in the DOM should be considered focused.
    // So in this case, just assume that the first canvas is focused.
    if (!window) {
        const int focused = MAIN_THREAD_EM_ASM_INT({
            return document.hasFocus();
        });
        if (focused) {
            window = device->windows;
        }
    }
    return window;
}

static EM_BOOL Emscripten_HandlePointerLockChange(int eventType, const EmscriptenPointerlockChangeEvent *changeEvent, void *userData)
{
    SDL_WindowData *window_data = (SDL_WindowData *)userData;
    // keep track of lock losses, so we can regrab if/when appropriate.
    window_data->has_pointer_lock = changeEvent->isActive;
    return 0;
}

static EM_BOOL Emscripten_HandlePointerLockChangeGlobal(int eventType, const EmscriptenPointerlockChangeEvent *changeEvent, void *userData)
{
    SDL_VideoDevice *device = userData;
    bool prevent_default = false;
    SDL_Window *window;

    for (window = device->windows; window; window = window->next) {
        prevent_default |= Emscripten_HandlePointerLockChange(eventType, changeEvent, window->internal);
    }

    return prevent_default;
}

static EM_BOOL Emscripten_HandleWheel(int eventType, const EmscriptenWheelEvent *wheelEvent, void *userData)
{
    SDL_WindowData *window_data = userData;

    float deltaY = wheelEvent->deltaY;
    float deltaX = wheelEvent->deltaX;

    switch (wheelEvent->deltaMode) {
    case DOM_DELTA_PIXEL:
        deltaX /= 100; // 100 pixels make up a step
        deltaY /= 100; // 100 pixels make up a step
        break;
    case DOM_DELTA_LINE:
        deltaX /= 3; // 3 lines make up a step
        deltaY /= 3; // 3 lines make up a step
        break;
    case DOM_DELTA_PAGE:
        deltaX *= 80; // A page makes up 80 steps
        deltaY *= 80; // A page makes up 80 steps
        break;
    }

    if (wheelEvent->mouse.ctrlKey && SDL_EventEnabled(SDL_EVENT_PINCH_UPDATE)) {
        // Browsers emit "wheel" event with "ctrlKey" flag active when the user does a pinch gesture.

        // makes touch and wheel zoom events match better
        double scale = SDL_sqrt(deltaY > 0 ? deltaY : -deltaY); 
        if (deltaY < 0) { scale *= -1.0; }
        scale = SDL_pow(0.885, scale);

        // We send all events as web target doesn't accumulate scale value like desktop targets.
        SDL_SendPinch(SDL_EVENT_PINCH_BEGIN, 0, window_data->window, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f);
        SDL_SendPinch(SDL_EVENT_PINCH_UPDATE, 0, window_data->window, (float)scale, -1.0f, -1.0f, -1.0f, -1.0f);
        SDL_SendPinch(SDL_EVENT_PINCH_END, 0, window_data->window, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f);
        return true;
    }

    SDL_SendMouseWheel(0, window_data->window, SDL_DEFAULT_MOUSE_ID, deltaX, -deltaY, SDL_MOUSEWHEEL_NORMAL);
    return SDL_EventEnabled(SDL_EVENT_MOUSE_WHEEL);
}

static EM_BOOL Emscripten_HandleFocus(int eventType, const EmscriptenFocusEvent *focusEvent, void *userData)
{
    SDL_VideoDevice *device = userData;
    SDL_Window *window = Emscripten_GetFocusedWindow(device);

    SDL_EventType sdl_event_type;

    /* If the user switches away while keys are pressed (such as
     * via Alt+Tab), key release events won't be received. */
    if (eventType == EMSCRIPTEN_EVENT_BLUR) {
        SDL_ResetKeyboard();
    }

    sdl_event_type = (eventType == EMSCRIPTEN_EVENT_FOCUS) ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
    SDL_SetKeyboardFocus(sdl_event_type == SDL_EVENT_WINDOW_FOCUS_GAINED ? window : NULL);
    return SDL_EventEnabled(sdl_event_type);
}

static bool IsFunctionKey(SDL_Scancode scancode)
{
    if (scancode >= SDL_SCANCODE_F1 && scancode <= SDL_SCANCODE_F12) {
        return true;
    }
    if (scancode >= SDL_SCANCODE_F13 && scancode <= SDL_SCANCODE_F24) {
        return true;
    }
    return false;
}

/* This is a great tool to see web keyboard events live:
 * https://w3c.github.io/uievents/tools/key-event-viewer.html
 */
static EM_BOOL Emscripten_HandleKey(int eventType, const EmscriptenKeyboardEvent *keyEvent, void *userData)
{
    SDL_WindowData *window_data = (SDL_WindowData *)userData;
    SDL_Scancode scancode = Emscripten_MapScanCode(keyEvent->code);
    SDL_Keycode keycode = SDLK_UNKNOWN;
    bool prevent_default = false;
    bool is_nav_key = false;

    if (scancode == SDL_SCANCODE_UNKNOWN) {
        if (SDL_strcmp(keyEvent->key, "Sleep") == 0) {
            scancode = SDL_SCANCODE_SLEEP;
        } else if (SDL_strcmp(keyEvent->key, "ChannelUp") == 0) {
            scancode = SDL_SCANCODE_CHANNEL_INCREMENT;
        } else if (SDL_strcmp(keyEvent->key, "ChannelDown") == 0) {
            scancode = SDL_SCANCODE_CHANNEL_DECREMENT;
        } else if (SDL_strcmp(keyEvent->key, "MediaPlay") == 0) {
            scancode = SDL_SCANCODE_MEDIA_PLAY;
        } else if (SDL_strcmp(keyEvent->key, "MediaPause") == 0) {
            scancode = SDL_SCANCODE_MEDIA_PAUSE;
        } else if (SDL_strcmp(keyEvent->key, "MediaRecord") == 0) {
            scancode = SDL_SCANCODE_MEDIA_RECORD;
        } else if (SDL_strcmp(keyEvent->key, "MediaFastForward") == 0) {
            scancode = SDL_SCANCODE_MEDIA_FAST_FORWARD;
        } else if (SDL_strcmp(keyEvent->key, "MediaRewind") == 0) {
            scancode = SDL_SCANCODE_MEDIA_REWIND;
        } else if (SDL_strcmp(keyEvent->key, "Close") == 0) {
            scancode = SDL_SCANCODE_AC_CLOSE;
        } else if (SDL_strcmp(keyEvent->key, "New") == 0) {
            scancode = SDL_SCANCODE_AC_NEW;
        } else if (SDL_strcmp(keyEvent->key, "Open") == 0) {
            scancode = SDL_SCANCODE_AC_OPEN;
        } else if (SDL_strcmp(keyEvent->key, "Print") == 0) {
            scancode = SDL_SCANCODE_AC_PRINT;
        } else if (SDL_strcmp(keyEvent->key, "Save") == 0) {
            scancode = SDL_SCANCODE_AC_SAVE;
        } else if (SDL_strcmp(keyEvent->key, "Props") == 0) {
            scancode = SDL_SCANCODE_AC_PROPERTIES;
        }
    }

    if (scancode == SDL_SCANCODE_UNKNOWN) {
        // KaiOS Left Soft Key and Right Soft Key, they act as OK/Next/Menu and Cancel/Back/Clear
        if (SDL_strcmp(keyEvent->key, "SoftLeft") == 0) {
            scancode = SDL_SCANCODE_AC_FORWARD;
        } else if (SDL_strcmp(keyEvent->key, "SoftRight") == 0) {
            scancode = SDL_SCANCODE_AC_BACK;
        }
    }

    if (keyEvent->location == 0 && SDL_utf8strlen(keyEvent->key) == 1) {
        const char *key = keyEvent->key;
        keycode = SDL_StepUTF8(&key, NULL);
        if (keycode == SDL_INVALID_UNICODE_CODEPOINT) {
            keycode = SDLK_UNKNOWN;
        }
    }

    if (keycode != SDLK_UNKNOWN) {
        prevent_default = SDL_SendKeyboardKeyAndKeycode(0, SDL_DEFAULT_KEYBOARD_ID, 0, scancode, keycode, (eventType == EMSCRIPTEN_EVENT_KEYDOWN));
    } else {
        prevent_default = SDL_SendKeyboardKey(0, SDL_DEFAULT_KEYBOARD_ID, 0, scancode, (eventType == EMSCRIPTEN_EVENT_KEYDOWN));
    }

    /* if TEXTINPUT events are enabled we can't prevent keydown or we won't get keypress
     * we need to ALWAYS prevent backspace and tab otherwise chrome takes action and does bad navigation UX
     */
    if ((scancode == SDL_SCANCODE_BACKSPACE) ||
        (scancode == SDL_SCANCODE_TAB) ||
        (scancode == SDL_SCANCODE_LEFT) ||
        (scancode == SDL_SCANCODE_UP) ||
        (scancode == SDL_SCANCODE_RIGHT) ||
        (scancode == SDL_SCANCODE_DOWN) ||
        IsFunctionKey(scancode) ||
        keyEvent->ctrlKey) {
        is_nav_key = true;
    }

    if ((eventType == EMSCRIPTEN_EVENT_KEYDOWN) && SDL_TextInputActive(window_data->window) && !is_nav_key) {
        prevent_default = false;
    }

    return prevent_default;
}

static EM_BOOL Emscripten_HandleKeyPress(int eventType, const EmscriptenKeyboardEvent *keyEvent, void *userData)
{
    SDL_WindowData *window_data = (SDL_WindowData *)userData;

    if (SDL_TextInputActive(window_data->window)) {
        if (SDL_utf8strlen(keyEvent->key) == 1) {
            SDL_SendKeyboardText(keyEvent->key);
            return EM_TRUE;
        }
    }
    return EM_FALSE;
}

static void Emscripten_UnlockOrientation(void)
{
    const bool had_screen_orientation_unlock = MAIN_THREAD_EM_ASM_INT({
        if (!screen?.orientation?.unlock) {
            return 0;  // not supported on this browser.
        }
        screen.orientation.unlock();
        return 1;  // we don't care if it worked, we care if the API existed.
    }) != 0;

    if (!had_screen_orientation_unlock) {
        emscripten_unlock_orientation();  // probably will work with older APIs Emscripten currently supports.
    }
}

static void Emscripten_LockOrientation(void)
{
    const char *consthint = SDL_GetHint(SDL_HINT_ORIENTATIONS);
    if (!consthint) {
        return;  // nothing to do.
    }

    char *hint = SDL_strdup(consthint);  // need to be non-const for SDL_strtok_r to modify.
    if (!hint) {
        return;   // oh well.
    }

    int allowed_orientations = 0;
    char *saveptr = NULL;
    for (char *tok = SDL_strtok_r(hint, " ", &saveptr); tok != NULL; tok = SDL_strtok_r(NULL, " ", &saveptr)) {
        if (SDL_strcmp(tok, "LandscapeLeft") == 0) {
            allowed_orientations |= EMSCRIPTEN_ORIENTATION_LANDSCAPE_PRIMARY;
        } else if (SDL_strcmp(tok, "LandscapeRight") == 0) {
            allowed_orientations |= EMSCRIPTEN_ORIENTATION_LANDSCAPE_SECONDARY;
        } else if (SDL_strcmp(tok, "Portrait") == 0) {
            allowed_orientations |= EMSCRIPTEN_ORIENTATION_PORTRAIT_PRIMARY;
        } else if (SDL_strcmp(tok, "PortraitUpsideDown") == 0) {
            allowed_orientations |= EMSCRIPTEN_ORIENTATION_PORTRAIT_SECONDARY;
        }
    }

    SDL_free(hint);

    if (allowed_orientations) {
        // !!! FIXME: Emscripten doesn't offer screen.orientation.lock yet:
        // !!! FIXME: https://github.com/emscripten-core/emscripten/issues/18693
        //#define EMSCRIPTEN_ORIENTATION_PORTRAIT_PRIMARY    1
        //#define EMSCRIPTEN_ORIENTATION_PORTRAIT_SECONDARY  2
        //#define EMSCRIPTEN_ORIENTATION_LANDSCAPE_PRIMARY   4
        //#define EMSCRIPTEN_ORIENTATION_LANDSCAPE_SECONDARY 8
        const bool had_screen_orientation_lock = MAIN_THREAD_EM_ASM_INT({
            if (!screen?.orientation?.lock) {
                return 0;  // not supported on this browser.
            }

            const allowed_orientations = $0;
            let orientation = 'any';
            switch (allowed_orientations) {
                case 1: orientation = 'portrait-primary'; break;
                case 2: orientation = 'portrait-secondary'; break;
                case 3: orientation = 'portrait'; break;
                case 4: orientation = 'landscape-primary'; break;
                case 8: orientation = 'landscape-secondary'; break;
                case 12: orientation = 'landscape'; break;
                default: break;
            }

            screen.orientation.lock(orientation);
            return 1;  // we don't care if it worked, we care if the API existed.
        }, allowed_orientations) != 0;

        if (!had_screen_orientation_lock) {
            emscripten_lock_orientation(allowed_orientations);  // probably will work with older APIs Emscripten currently supports.
        }
    }
}

static void SDLCALL Emscripten_OrientationsHintChanged(void *userdata, const char *name, const char *oldValue, const char *hint)
{
    // Skip the initial callback when the hint callback is added
    if (oldValue == hint) {
        return;
    }

    // The orientation can only be locked while fullscreen, otherwise it's applied when entering fullscreen
    EmscriptenFullscreenChangeEvent fsevent;
    if (emscripten_get_fullscreen_status(&fsevent) == EMSCRIPTEN_RESULT_SUCCESS && fsevent.isFullscreen) {
        Emscripten_UnlockOrientation();
        Emscripten_LockOrientation();
    }
}

static void Emscripten_HandleFullscreenChange(SDL_WindowData *window_data, bool fullscreen)
{
    window_data->fullscreen_change_in_progress = FULLSCREEN_IDLE;
    window_data->fullscreen_on_parent = false;

    if (fullscreen) {
        SDL_SendWindowEvent(window_data->window, SDL_EVENT_WINDOW_ENTER_FULLSCREEN, 0, 0);
    } else {
        SDL_SendWindowEvent(window_data->window, SDL_EVENT_WINDOW_LEAVE_FULLSCREEN, 0, 0);
    }

    SDL_UpdateFullscreenMode(window_data->window, fullscreen, false);
    if (fullscreen && !window_data->owns_canvas && !(window_data->window->flags & SDL_WINDOW_HIDDEN)) {
        // Another window may have been shown while the browser waited for a gesture.
        Emscripten_ActivateCanvas(SDL_GetVideoDevice(), window_data->window);
    } else {
        Emscripten_UpdateCanvasSize(window_data, NULL);
    }

    // if there was a fullscreen change request while we were still animating over to the new state, fire it now that we're officially idle again.
    bool settled = true;
    if (window_data->queued_fullscreen_request != -1) {  // -1==nothing pending.
        const bool want_fullscreen = (window_data->queued_fullscreen_request != 0);
        window_data->queued_fullscreen_request = -1;
        if (want_fullscreen != fullscreen) {  // if we aren't already there...
            SDL_SetWindowFullscreen(window_data->window, want_fullscreen);
            settled = false;
        }
    }

    if (settled) {   // not changing fullscreen mode again right now? Set up orientation locks.
        Emscripten_UnlockOrientation();
        if (fullscreen) {
            Emscripten_LockOrientation();
        }
    }
}

static EM_BOOL Emscripten_HandleFullscreenChangeGlobal(int eventType, const EmscriptenFullscreenChangeEvent *fullscreenChangeEvent, void *userData)
{
    SDL_VideoDevice *device = userData;
    SDL_WindowData *target = NULL;
    bool enter = false;
    SDL_Window *window = NULL;
    for (window = device->windows; window != NULL; window = window->next) {
        if (!window->internal || ((window->flags & SDL_WINDOW_HIDDEN) &&
            !(window->flags & SDL_WINDOW_FULLSCREEN) && !window->internal->fullscreen_change_in_progress)) {
            continue;
        }
        const char *canvas_id = window->internal->canvas_id;
        SDL_WindowData *data = window->internal;
        // A page can leave fullscreen without any SDL window being
        // fullscreen. Probe its normal layout once, on the next pump.
        if (!fullscreenChangeEvent->isFullscreen && data->size_state == CANVAS_FULLSCREEN_CSS) {
            data->size_state = CANVAS_WAITING_FOR_LAYOUT;
        }
        // Showing a window can request an exit from a fullscreen page
        // before the window itself has ever been fullscreen.
        const bool was_fullscreen = (window->flags & SDL_WINDOW_FULLSCREEN) || data->fullscreen_change_in_progress == FULLSCREEN_LEAVING;
        if (!data->owns_canvas && !data->fullscreen_change_in_progress && !was_fullscreen) {
            continue;
        }

        // A selector need not be an ID, and the SDK can truncate a long ID.
        // Match the active element and keep the event ID for queued changes.
        const int change = MAIN_THREAD_EM_ASM_INT({
            const canvas = document.querySelector(UTF8ToString($0));
            if (!canvas) {
                return 0;
            }
            const id = UTF8ToString($1);
            if (!$2) {
                return $3 || (id && canvas.id === id) ? -1 : 0;
            }
            const active = document.fullscreenElement || document.webkitFullscreenElement;
            if (canvas === active || (id && canvas.id === id)) {
                return 1;
            }
            // A page can put a parent in fullscreen without making
            // the canvas itself fullscreen. Its CSS may still change.
            // A worker can receive this after SDL accepted the parent.
            if ((!$3 || $4) && active && active.contains(canvas)) {
                return 2;
            }
            // Leaving a nested fullscreen canvas can reveal a fullscreen
            // element underneath it without exiting browser fullscreen.
            return $3 && document.fullscreenElement && !canvas.matches(":fullscreen") ? -1 : 0;
        }, canvas_id, fullscreenChangeEvent->id, (int)fullscreenChangeEvent->isFullscreen, (int)was_fullscreen, (int)data->fullscreen_on_parent);
        if (change == 2 || (!change && !fullscreenChangeEvent->isFullscreen)) {
            // Chromium need not send a resize when the page toggles
            // fullscreen. Refresh layout without changing SDL's flags.
            if (data->owns_canvas && ((window->flags & SDL_WINDOW_RESIZABLE) || data->fullscreen_on_parent)) {
                data->fullscreen_on_parent = (change == 2);
                data->fullscreen_size_pending = true;
            }
            continue;
        }
        if (change && (!target || data->fullscreen_change_in_progress)) {
            // Prefer the requester over a visible peer sharing the canvas.
            target = data;
            enter = change > 0;
            if (data->fullscreen_change_in_progress) {
                break;
            }
        } else if (change < 0 && data->owns_canvas) {
            // A hidden fullscreen peer can leave a different window in charge of the canvas.
            data->fullscreen_size_pending = true;
        }
    }
    if (target) {
        if (!enter && fullscreenChangeEvent->isFullscreen && !target->external_size) {
            // A parent revealed by a nested exit may have its own CSS.
            target->size_state = CANVAS_WAITING_FOR_LAYOUT;
        }
        Emscripten_HandleFullscreenChange(target, enter);
    }
    return EM_FALSE;
}

void Emscripten_UpdateCanvasSize(SDL_WindowData *data, const EmscriptenUiEvent *uiEvent)
{
    SDL_Window *window = data->window;
    const bool fill_document = (Emscripten_fill_document_window == window);
    const bool fullscreen = (window->flags & SDL_WINDOW_FULLSCREEN) || data->fullscreen_on_parent;
    const bool resizable = (window->flags & SDL_WINDOW_RESIZABLE) != 0;
    double ratio, w, h;

    if (!data->owns_canvas) {
        return;
    }
    ratio = (window->flags & SDL_WINDOW_HIGH_PIXEL_DENSITY) ? emscripten_get_device_pixel_ratio() : 1.0;
    if (fullscreen && !data->fullscreen_on_parent) {
        if (!Emscripten_GetCanvasCSSSize(data, &w, &h)) {
            return;
        }
    } else if (fill_document) {
        // Follow the viewport even if the page makes a parent fullscreen.
        w = uiEvent ? uiEvent->windowInnerWidth : MAIN_THREAD_EM_ASM_INT({ return window.innerWidth; });
        h = uiEvent ? uiEvent->windowInnerHeight : MAIN_THREAD_EM_ASM_INT({ return window.innerHeight; });
    } else if (resizable || data->fullscreen_on_parent || data->size_state != CANVAS_SIZE_KNOWN) {
        // A media query can add or remove CSS sizing. Never scale the
        // previous backing dimensions as if they were new CSS pixels.
        if (data->size_state == CANVAS_WAITING_FOR_LAYOUT &&
            (emscripten_get_element_css_size(data->canvas_id, &w, &h) != EMSCRIPTEN_RESULT_SUCCESS || w < 0.5 || h < 0.5)) {
            return;
        }
        if (!Emscripten_DetectCanvasSize(data, &w, &h)) {
            return;
        }
    } else {
        // Fixed-size windows can still move between displays with different densities.
        if (uiEvent && ratio == data->pixel_ratio) {
            return;
        }
        w = data->non_fill_document_width;
        h = data->non_fill_document_height;
    }

    // Keep the last usable size while the page hides or collapses the canvas.
    if (w >= 0.5 && h >= 0.5) {
        data->pixel_ratio = ratio;
        Emscripten_SetCanvasSize(data, w, h);
        SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_RESIZED, (int)SDL_lround(w), (int)SDL_lround(h));
    }
}

static EM_BOOL Emscripten_HandleResizeGlobal(int eventType, const EmscriptenUiEvent *uiEvent, void *userData)
{
    SDL_VideoDevice *device = userData;
    for (SDL_Window *window = device->windows; window; window = window->next) {
        if (window->internal && !(window->flags & SDL_WINDOW_HIDDEN)) {
            Emscripten_UpdateCanvasSize(window->internal, uiEvent);
        }
    }

    return EM_FALSE;
}

static EM_BOOL Emscripten_HandleVisibilityChangeGlobal(int eventType, const EmscriptenVisibilityChangeEvent *visEvent, void *userData)
{
    SDL_VideoDevice *device = userData;

    // A tab switch must not show an application-hidden window sharing the canvas.
    for (SDL_Window *window = device->windows, *next; window; window = next) {
        SDL_WindowData *data = window->internal;
        next = window->next;
        if (!data || window->is_destroying) {
            continue;
        }
        if (visEvent->hidden) {
            if (!(window->flags & SDL_WINDOW_HIDDEN)) {
                data->hidden_by_document = true;
                SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_HIDDEN, 0, 0);
            }
        } else if (data->hidden_by_document) {
            const SDL_WindowID id = window->id;
            data->hidden_by_document = false;
            if (data->owns_canvas) {
                Emscripten_ActivateCanvas(device, window);
            }
            if (SDL_GetWindowFromID(id) == window) {
                SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_SHOWN, 0, 0);
            }
        }
    }
    return EM_FALSE;
}

static const char *Emscripten_HandleBeforeUnload(int eventType, const void *reserved, void *userData)
{
    /* This event will need to be handled synchronously, e.g. using
       SDL_AddEventWatch, as the page is being closed *now*. */
    SDL_SendQuit();  // the app might see this if they installed an event watcher.
    SDL_OnApplicationWillTerminate();  // calls SDL_AppQuit if appropriate, etc.
    return ""; // don't trigger confirmation dialog
}

static EM_BOOL Emscripten_HandleOrientationChange(int eventType, const EmscriptenOrientationChangeEvent *orientationChangeEvent, void *userData)
{
    SDL_DisplayOrientation orientation;
    switch (orientationChangeEvent->orientationIndex) {
        #define CHECK_ORIENTATION(emsdk, sdl) case EMSCRIPTEN_ORIENTATION_##emsdk: orientation = SDL_ORIENTATION_##sdl; break
        CHECK_ORIENTATION(LANDSCAPE_PRIMARY, LANDSCAPE);
        CHECK_ORIENTATION(LANDSCAPE_SECONDARY, LANDSCAPE_FLIPPED);
        CHECK_ORIENTATION(PORTRAIT_PRIMARY, PORTRAIT);
        CHECK_ORIENTATION(PORTRAIT_SECONDARY, PORTRAIT_FLIPPED);
        #undef CHECK_ORIENTATION
        default: orientation = SDL_ORIENTATION_UNKNOWN; break;
    }

    SDL_WindowData *window_data = (SDL_WindowData *) userData;
    SDL_SendDisplayEvent(SDL_GetVideoDisplayForWindow(window_data->window), SDL_EVENT_DISPLAY_ORIENTATION, orientation, 0);

    // fake a UI event so we can tell the app the canvas might have resized.
    EmscriptenUiEvent uiEvent;
    SDL_zero(uiEvent);
    uiEvent.documentBodyClientWidth = MAIN_THREAD_EM_ASM_INT( { return document.body.clientWidth; } );
    uiEvent.documentBodyClientHeight = MAIN_THREAD_EM_ASM_INT( { return document.body.clientHeight; } );
    uiEvent.windowInnerWidth = MAIN_THREAD_EM_ASM_INT( { return window.innerWidth; } );
    uiEvent.windowInnerHeight = MAIN_THREAD_EM_ASM_INT( { return window.innerHeight; } );
    uiEvent.windowOuterWidth = MAIN_THREAD_EM_ASM_INT( { return window.outerWidth; } );
    uiEvent.windowOuterHeight = MAIN_THREAD_EM_ASM_INT( { return window.outerHeight; } );
    uiEvent.scrollTop = MAIN_THREAD_EM_ASM_INT( { return window.pageXOffset; } );
    uiEvent.scrollLeft = MAIN_THREAD_EM_ASM_INT( { return window.pageYOffset; } );
    if (!(window_data->window->flags & SDL_WINDOW_HIDDEN)) {
        Emscripten_UpdateCanvasSize(window_data, &uiEvent);
    }

    return 0;
}

// IF YOU CHANGE THIS STRUCTURE, YOU NEED TO UPDATE THE JAVASCRIPT THAT FILLS IT IN: SDL3.makePointerEventCStruct, below.
#define PTRTYPE_MOUSE 1
#define PTRTYPE_TOUCH 2
#define PTRTYPE_PEN 3
typedef struct Emscripten_PointerEvent
{
    int pointer_type;
    int pointerid;
    int button;
    int buttons;
    int down;
    float movementX;
    float movementY;
    float targetX;
    float targetY;
    float pressure;
    float tangential_pressure;
    float tiltx;
    float tilty;
    float rotation;
} Emscripten_PointerEvent;

static SDL_WindowID mouse_touch_window_id;

static SDL_MouseButtonFlags Emscripten_GetMouseButtons(void)
{
    // Only release the mouse pointer. Touch and pen can be pressed at the same time.
    const SDL_Mouse *mouse = SDL_GetMouse();
    for (int i = 0; i < mouse->num_sources; ++i) {
        if (mouse->sources[i].mouseID == SDL_DEFAULT_MOUSE_ID) {
            return mouse->sources[i].buttonstate;
        }
    }
    return 0;
}

static void Emscripten_ReleaseMouseCapture(void)
{
    SDL_VideoDevice *device = SDL_GetVideoDevice();
    if (!device || Emscripten_GetMouseButtons()) {
        return;
    }

    // A pointerup or pointercancel can arrive on a different canvas. Clear
    // capture on the original window without dropping another window's focus.
    bool lose_focus = false;
    for (SDL_Window *window = device->windows; window; window = window->next) {
        if (window->internal && (window->flags & SDL_WINDOW_MOUSE_CAPTURE)) {
            window->flags &= ~SDL_WINDOW_MOUSE_CAPTURE;
            if (window->internal->mouse_focus_loss_pending) {
                window->internal->mouse_focus_loss_pending = false;
                if (window == SDL_GetMouseFocus()) {
                    lose_focus = true;
                }
            }
        }
    }
    if (lose_focus) {
        SDL_SetMouseFocus(NULL);
    }
}

static void Emscripten_ReleaseMouseButton(SDL_WindowData *data, Uint8 button, bool canceled)
{
    const SDL_Mouse *mouse = SDL_GetMouse();
    // Don't refocus a window that was hidden during the drag.
    SDL_Window *target = mouse->focus == data->window ? data->window : NULL;
    if (button == SDL_BUTTON_LEFT) {
        const SDL_WindowID origin = mouse_touch_window_id;
        mouse_touch_window_id = 0;
        // A document-level release can arrive on a different window. Finish
        // the emulated touch on its original window without changing focus.
        if (mouse->mouse_touch_events && (!target || target->id != origin)) {
            SDL_SendTouch(0, SDL_MOUSE_TOUCHID, SDL_BUTTON_LEFT, origin ? SDL_GetWindowFromID(origin) : NULL,
                          canceled ? SDL_EVENT_FINGER_CANCELED : SDL_EVENT_FINGER_UP, 0.0f, 0.0f, 1.0f);
            target = NULL;
        }
    }
    SDL_SendMouseButton(0, target, SDL_DEFAULT_MOUSE_ID, button, false);
    Emscripten_ReleaseMouseCapture();
}

static void Emscripten_ReleaseMouseButtons(SDL_WindowData *data, bool canceled)
{
    const SDL_MouseButtonFlags buttons = Emscripten_GetMouseButtons();
    for (Uint8 button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; ++button) {
        if (buttons & SDL_BUTTON_MASK(button)) {
            Emscripten_ReleaseMouseButton(data, button, canceled);
        }
    }
}

static void Emscripten_HandleMouseButton(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    Uint8 sdl_button;
    bool down = false;
    switch (event->button) {
        #define CHECK_MOUSE_BUTTON(jsbutton, downflag, sdlbutton) case jsbutton: sdl_button = SDL_BUTTON_##sdlbutton; down = (event->down != 0) || ((event->buttons & downflag) != 0); break
        CHECK_MOUSE_BUTTON(0, 1, LEFT);
        CHECK_MOUSE_BUTTON(1, 4, MIDDLE);
        CHECK_MOUSE_BUTTON(2, 2, RIGHT);
        CHECK_MOUSE_BUTTON(3, 8, X1);
        CHECK_MOUSE_BUTTON(4, 16, X2);
        #undef CHECK_MOUSE_BUTTON
        default: sdl_button = 0; break;
    }

    if (sdl_button) {
        const SDL_Mouse *mouse = SDL_GetMouse();
        SDL_assert(mouse != NULL);

        if (down) {
            if (mouse->relative_mode && !window_data->has_pointer_lock) {
                emscripten_request_pointerlock(window_data->canvas_id, 0); // try to regrab lost pointer lock.
            }
            if (mouse->mouse_touch_events && sdl_button == SDL_BUTTON_LEFT) {
                mouse_touch_window_id = window_data->window->id;
            }
            SDL_SendMouseButton(0, window_data->window, SDL_DEFAULT_MOUSE_ID, sdl_button, true);
            // Keep focus while dragging outside the canvas.
            if (mouse->auto_capture && Emscripten_GetMouseButtons()) {
                window_data->window->flags |= SDL_WINDOW_MOUSE_CAPTURE;
            }
        } else if (Emscripten_GetMouseButtons() & SDL_BUTTON_MASK(sdl_button)) {
            // The same pointerup can also reach the document listener.
            Emscripten_ReleaseMouseButton(window_data, sdl_button, false);
        }
    }
}

static bool Emscripten_GetPointerPosition(SDL_WindowData *data, const Emscripten_PointerEvent *event, float *x, float *y)
{
    double w, h;
    if (emscripten_get_element_css_size(data->canvas_id, &w, &h) != EMSCRIPTEN_RESULT_SUCCESS || w <= 0 || h <= 0) {
        // The canvas may have collapsed during a gesture. Keep the last
        // position, but still process button releases and focus changes.
        return false;
    }
    *x = (float)((data->has_pointer_lock ? event->movementX : event->targetX) * (data->window->w / w));
    *y = (float)((data->has_pointer_lock ? event->movementY : event->targetY) * (data->window->h / h));
    return true;
}

static void Emscripten_UpdateMouseFromEvent(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event->pointer_type == PTRTYPE_MOUSE);

    // Hidden windows (e.g. a shared GL-context window) may share the DOM canvas with the
    // visible window. Their pointer-event listeners would otherwise fire alongside the
    // visible window's, fighting over `mouse->focus` and producing events tagged with the
    // hidden window's ID -- causing downstream consumers that key by window ID to silently
    // drop them. Hidden windows shouldn't take part in user-input dispatch.
    if (window_data->window->flags & SDL_WINDOW_HIDDEN) {
        return;
    }

    float mx, my;
    if (Emscripten_GetPointerPosition(window_data, event, &mx, &my)) {
        SDL_SendMouseMotion(0, window_data->window, SDL_DEFAULT_MOUSE_ID, window_data->has_pointer_lock, mx, my);
    }

    Emscripten_HandleMouseButton(window_data, event);
}

static void Emscripten_UpdateTouchFromEvent(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event->pointer_type == PTRTYPE_TOUCH);

    const SDL_TouchID deviceId = 1;
    if (SDL_AddTouch(deviceId, SDL_TOUCH_DEVICE_DIRECT, "") < 0) {
        return;
    }

    const SDL_FingerID id = event->pointerid + 1;
    const bool down = (event->buttons & 1) != 0;
    double w, h;
    float x = 0.5f, y = 0.5f;
    if (emscripten_get_element_css_size(window_data->canvas_id, &w, &h) == EMSCRIPTEN_RESULT_SUCCESS && w > 0 && h > 0) {
        if (w > 1) {
            x = (float)(event->targetX / (w - 1));
        }
        if (h > 1) {
            y = (float)(event->targetY / (h - 1));
        }

        if (event->button == 0 && down) {
            SDL_SendTouch(0, deviceId, id, window_data->window, SDL_EVENT_FINGER_DOWN, x, y, 1.0f);
        }
        SDL_SendTouchMotion(0, deviceId, id, window_data->window, x, y, 1.0f);
    }

    if (event->button == 0 && !down) {
        // SDL_SendTouch uses the finger's last motion coordinates on release.
        SDL_SendTouch(0, deviceId, id, window_data->window, SDL_EVENT_FINGER_UP, x, y, 1.0f);
    }
}

static void Emscripten_UpdatePenFromEvent(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event->pointer_type == PTRTYPE_PEN);
    const SDL_PenID pen = SDL_FindPenByHandle((void *) (size_t) 1);   // something > 0 for the single pen handle.
    if (pen) {
        float mx, my;
        if (Emscripten_GetPointerPosition(window_data, event, &mx, &my)) {
            SDL_SendPenMotion(0, pen, window_data->window, mx, my);
        }

        if (event->button == 0) {  // pen touch
            bool down = ((event->buttons & 1) != 0);
            SDL_SendPenTouch(0, pen, window_data->window, false, down);
        } else if (event->button == 5) {  // eraser touch...? Not sure if this is right...
            bool down = ((event->buttons & 32) != 0);
            SDL_SendPenTouch(0, pen, window_data->window, true, down);
        } else if (event->button == 1) {
            bool down = ((event->buttons & 4) != 0);
            SDL_SendPenButton(0, pen, window_data->window, 2, down);
        } else if (event->button == 2) {
            bool down = ((event->buttons & 2) != 0);
            SDL_SendPenButton(0, pen, window_data->window, 1, down);
        }

        SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_PRESSURE, event->pressure);
        SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_TANGENTIAL_PRESSURE, event->tangential_pressure);
        SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_XTILT, event->tiltx);
        SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_YTILT, event->tilty);
        SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_ROTATION, event->rotation);
    }
}

static void Emscripten_UpdatePointerFromEvent(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event != NULL);
    if (event->pointer_type == PTRTYPE_MOUSE) {
        Emscripten_UpdateMouseFromEvent(window_data, event);
    } else if (event->pointer_type == PTRTYPE_TOUCH) {
        Emscripten_UpdateTouchFromEvent(window_data, event);
    } else if (event->pointer_type == PTRTYPE_PEN) {
        Emscripten_UpdatePenFromEvent(window_data, event);
    } else {
        SDL_assert(!"Unexpected pointer event type");
    }
}

static void Emscripten_HandleMouseFocus(SDL_WindowData *window_data, const Emscripten_PointerEvent *event, bool isenter)
{
    SDL_assert(event->pointer_type == PTRTYPE_MOUSE);

    // Hidden windows shouldn't ever become the mouse-focus target.
    if (window_data->window->flags & SDL_WINDOW_HIDDEN) {
        return;
    }

    float mx, my;
    if (!window_data->has_pointer_lock && Emscripten_GetPointerPosition(window_data, event, &mx, &my)) {
        SDL_SendMouseMotion(0, window_data->window, SDL_GLOBAL_MOUSE_ID, false, mx, my);
    }

    if (isenter && window_data->mouse_focus_loss_pending) {
        window_data->mouse_focus_loss_pending = false;  // just drop the state, but don't send the enter event.
    } else if (!isenter && (window_data->window->flags & SDL_WINDOW_MOUSE_CAPTURE)) {
        window_data->mouse_focus_loss_pending = true;  // waiting on a mouse button to let go before we send the mouse focus update.
    } else {
        SDL_SetMouseFocus(isenter ? window_data->window : NULL);
    }
}

static void Emscripten_HandlePenEnter(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event->pointer_type == PTRTYPE_PEN);

    // event->pointerid is one continuous interaction; it doesn't necessarily track a specific tool over time, like the same finger's ID changed on each new touch event.
    // as such, we only expose a single pen, and when the touch ends, we say it lost proximity instead of the calling SDL_RemovePenDevice().

    SDL_PenID pen = SDL_FindPenByHandle((void *) (size_t) 1);  // something > 0 for the single pen handle.
    if (pen) {
        SDL_SendPenProximity(0, pen, window_data->window, true, true);
    } else {
        // Web browsers offer almost none of this information as specifics, but can without warning offer any of these specific things.
        SDL_PenInfo peninfo;
        SDL_zero(peninfo);
        peninfo.capabilities = SDL_PEN_CAPABILITY_PRESSURE | SDL_PEN_CAPABILITY_ROTATION | SDL_PEN_CAPABILITY_XTILT | SDL_PEN_CAPABILITY_YTILT | SDL_PEN_CAPABILITY_TANGENTIAL_PRESSURE | SDL_PEN_CAPABILITY_ERASER;
        peninfo.max_tilt = 90.0f;
        peninfo.num_buttons = 2;
        peninfo.subtype = SDL_PEN_TYPE_PEN;
        SDL_AddPenDevice(0, NULL, window_data->window, &peninfo, (void *) (size_t) 1, true);
    }

    Emscripten_UpdatePenFromEvent(window_data, event);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_HandlePointerEnter(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event != NULL);
    if (event->pointer_type == PTRTYPE_MOUSE) {
        Emscripten_HandleMouseFocus(window_data, event, true);
    } else if (event->pointer_type == PTRTYPE_PEN) {
        Emscripten_HandlePenEnter(window_data, event);
    } else if (event->pointer_type == PTRTYPE_TOUCH) {
        // do nothing.
    } else {
        SDL_assert(!"Unexpected pointer event type");
    }
}

static void Emscripten_HandlePenLeave(SDL_WindowData *window_data, const Emscripten_PointerEvent *event, bool canceled)
{
    const SDL_PenID pen = SDL_FindPenByHandle((void *) (size_t) 1);   // something > 0 for the single pen handle.
    if (pen) {
        const SDL_PenInputFlags state = SDL_GetPenStatus(pen, NULL, 0);
        if (canceled) {
            // pointercancel need not identify the active tip. Release it at the
            // last position, then clear side buttons before a possible reentry.
            if (state & SDL_PEN_INPUT_DOWN) {
                SDL_SendPenTouch(0, pen, window_data->window, (state & SDL_PEN_INPUT_ERASER_TIP) != 0, false);
            }
            if (state & SDL_PEN_INPUT_IN_PROXIMITY) {
                SDL_SendPenAxis(0, pen, window_data->window, SDL_PEN_AXIS_PRESSURE, 0.0f);
                SDL_SendPenProximity(0, pen, window_data->window, false, true);
            }
        } else if (state & SDL_PEN_INPUT_IN_PROXIMITY) {
            Emscripten_UpdatePenFromEvent(window_data, event);
            SDL_SendPenProximity(0, pen, window_data->window, false, false);
        }
    }
}

static void Emscripten_HandleTouchCancel(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event->pointer_type == PTRTYPE_TOUCH);

    const SDL_TouchID deviceId = 1;
    if (SDL_AddTouch(deviceId, SDL_TOUCH_DEVICE_DIRECT, "") < 0) {
        return;
    }

    // A canceled finger also keeps its last valid coordinates.
    const SDL_FingerID id = event->pointerid + 1;
    SDL_SendTouch(0, deviceId, id, window_data->window, SDL_EVENT_FINGER_CANCELED, 0.0f, 0.0f, 1.0f);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_HandlePointerLeave(SDL_WindowData *window_data, const Emscripten_PointerEvent *event, bool canceled)
{
    SDL_assert(event != NULL);
    if (event->pointer_type == PTRTYPE_MOUSE) {
        if (canceled && window_data->owns_canvas) {
            // The browser cancels the whole mouse pointer even if another
            // SDL window gained focus during the drag.
            Emscripten_ReleaseMouseButtons(window_data, true);
        }
        if (SDL_GetMouseFocus() == window_data->window) {
            Emscripten_HandleMouseFocus(window_data, event, false);
        }
    } else if (event->pointer_type == PTRTYPE_PEN) {
        Emscripten_HandlePenLeave(window_data, event, canceled);
    } else if (event->pointer_type == PTRTYPE_TOUCH) {
        Emscripten_HandleTouchCancel(window_data, event);
    } else {
        SDL_assert(!"Unexpected pointer event type");
    }
}

EMSCRIPTEN_KEEPALIVE void Emscripten_HandlePointerGeneric(SDL_WindowData *window_data, const Emscripten_PointerEvent *event)
{
    SDL_assert(event != NULL);
    Emscripten_UpdatePointerFromEvent(window_data, event);
}

static void Emscripten_prep_pointer_event_callbacks(void)
{
    MAIN_THREAD_EM_ASM({
        var SDL3 = Module['SDL3'];

        if (SDL3.makePointerEventCStruct === undefined) {
            SDL3.makePointerEventCStruct = function(left, top, event) {
                var ptrtype = 0;
                if (event.pointerType == "mouse") {
                    ptrtype = 1;
                } else if (event.pointerType == "touch") {
                    ptrtype = 2;
                } else if (event.pointerType == "pen") {
                    ptrtype = 3;
                } else {
                    return 0;
                }

                var ptr = _SDL_malloc($0);
                if (ptr != 0) {
                    var idx = SDL3.CPtrToHeap32Index(ptr);
                    HEAP32[idx++] = ptrtype;
                    HEAP32[idx++] = event.pointerId;
                    HEAP32[idx++] = (typeof(event.button) !== "undefined") ? event.button : -1;
                    HEAP32[idx++] = event.buttons;
                    HEAP32[idx++] = (event.type == "pointerdown") ? 1 : 0;
                    HEAPF32[idx++] = event.movementX;
                    HEAPF32[idx++] = event.movementY;
                    HEAPF32[idx++] = event.clientX - left;
                    HEAPF32[idx++] = event.clientY - top;
                    if (ptrtype == 3) {
                        HEAPF32[idx++] = event.pressure;
                        HEAPF32[idx++] = event.tangentialPressure;
                        HEAPF32[idx++] = event.tiltX;
                        HEAPF32[idx++] = event.tiltY;
                        HEAPF32[idx++] = event.twist;
                    }
                }
                return ptr;
            };
        }
    }, sizeof (Emscripten_PointerEvent));
}

static void Emscripten_set_pointer_event_callbacks(SDL_WindowData *data)
{
    Emscripten_prep_pointer_event_callbacks();

    MAIN_THREAD_EM_ASM({
        const target = document.querySelector(UTF8ToString($1));
        if (!target) {
            return;
        }
        const SDL3 = Module['SDL3'];
        const data = SDL3.JSVarToCPtr($0);
        const handlers = SDL3.pointerHandlers || (SDL3.pointerHandlers = new Map());
        const events = (["pointerenter", "pointerleave", "pointercancel", "pointerdown", "pointermove", "pointerup"]);

        function handlePointer(event) {
            const rect = target.getBoundingClientRect();
            const ptr = SDL3.makePointerEventCStruct(rect.left, rect.top, event);
            if (ptr) {
                try {
                    if (event.type === "pointerenter") {
                        _Emscripten_HandlePointerEnter(data, ptr);
                    } else if (event.type === "pointerleave" || event.type === "pointercancel") {
                        _Emscripten_HandlePointerLeave(data, ptr, event.type === "pointercancel");
                    } else {
                        _Emscripten_HandlePointerGeneric(data, ptr);
                    }
                } finally {
                    _SDL_free(ptr);
                }
            }
        }

        // Multiple SDL windows can share one canvas. Use the original target
        // for removal even if the application replaces it in the document.
        const shared = Array.from(handlers.values()).find(entry => entry.target === target);
        const touchAction = shared ? shared.touchAction : target.style.touchAction;
        handlers.set(data, { target, touchAction, events, handlePointer });
        target.style.touchAction = "none";
        for (const type of events) {
            target.addEventListener(type, handlePointer);
        }
    }, data, data->canvas_id);
}

static void Emscripten_unset_pointer_event_callbacks(SDL_WindowData *data)
{
    MAIN_THREAD_EM_ASM({
        const SDL3 = Module['SDL3'];
        const data = SDL3.JSVarToCPtr($0);
        const handlers = SDL3.pointerHandlers;
        const entry = handlers && handlers.get(data);
        if (entry) {
            handlers.delete(data);
            for (const type of entry.events) {
                entry.target.removeEventListener(type, entry.handlePointer);
            }
            if (!Array.from(handlers.values()).some(other => other.target === entry.target)) {
                entry.target.style.touchAction = entry.touchAction;
            }
        }
    }, data);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_HandleMouseButtonUpGlobal(SDL_VideoDevice *device, const Emscripten_PointerEvent *event)
{
    SDL_assert(device != NULL);
    SDL_assert(event != NULL);
    if (event->pointer_type == PTRTYPE_MOUSE && Emscripten_GetMouseButtons()) {
        SDL_Window *window = SDL_GetMouseFocus();
        if (!window) {
            window = device->windows;
        }
        if (window && window->internal) {
            if (!event->buttons) {
                // Only the last release sends pointerup. Earlier releases
                // can arrive as pointermove outside the canvas.
                Emscripten_ReleaseMouseButtons(window->internal, false);
            } else {
                Emscripten_HandleMouseButton(window->internal, event);
            }
        }
    }
}

static void Emscripten_set_global_mouseup_callback(SDL_VideoDevice *device)
{
    Emscripten_prep_pointer_event_callbacks();

    MAIN_THREAD_EM_ASM({
        var target = document;
        if (target) {
            target.sdlEventHandlerMouseButtonUpGlobal = function(event) {
                var SDL3 = Module['SDL3'];
                var d = SDL3.makePointerEventCStruct(0, 0, event);
                if (d != 0)
                {
                    _Emscripten_HandleMouseButtonUpGlobal(SDL3.JSVarToCPtr($0), d);
                    _SDL_free(d);
                }
            };
            target.addEventListener("pointerup", target.sdlEventHandlerMouseButtonUpGlobal);
        }
    }, device);
}

static void Emscripten_unset_global_mouseup_callback(SDL_VideoDevice *device)
{
    MAIN_THREAD_EM_ASM({
        var target = document;
        if (target) {
            target.removeEventListener("pointerup", target.sdlEventHandlerMouseButtonUpGlobal);
            target.sdlEventHandlerMouseButtonUpGlobal = undefined;
        }
    });
}

EMSCRIPTEN_KEEPALIVE void Emscripten_SendDragEvent(SDL_WindowData *window_data, float x, float y)
{
    SDL_Window *window = window_data->window;
    SDL_SendDropPosition(window, x * window->w, y * window->h);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_SendDragCompleteEvent(SDL_WindowData *window_data)
{
    SDL_SendDropComplete(window_data->window);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_SendDragTextEvent(SDL_WindowData *window_data, char *text)
{
    SDL_SendDropText(window_data->window, text);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_SendDragFileEvent(SDL_WindowData *window_data, char *filename)
{
    SDL_SendDropFile(window_data->window, NULL, filename);
}

EM_JS_DEPS(dragndrop, "$stringToNewUTF8");

static void Emscripten_set_drag_event_callbacks(SDL_WindowData *data)
{
    MAIN_THREAD_EM_ASM({
        const target = document.querySelector(UTF8ToString($1));
        if (!target) {
            return;
        }

        const SDL3 = Module['SDL3'];
        const drops = SDL3.drops || (SDL3.drops = { windows: new Map(), next: 0 });
        const root = "/tmp/filedrop";
        const paths = [];
        const queue = [];
        let data = SDL3.JSVarToCPtr($0);
        let dragging = false;
        let dispatching = false;
        let reader = null;

        function sendString(send, value) {
            const ptr = SDL3.JSVarToCPtr(stringToNewUTF8(value));
            if (ptr) {
                try {
                    send(data, ptr);
                } finally {
                    _Emscripten_force_free(ptr);
                }
            }
        }

        function stat(path) {
            try { return FS.lstat(path); } catch (e) { return null; }
        }

        // The application can move or replace a dropped file before destroying the window.
        function removePath(path, ino) {
            try {
                const info = FS.lstat(path);
                if (info.ino === ino) {
                    if (FS.isDir(info.mode)) {
                        FS.rmdir(path);
                    } else {
                        FS.unlink(path);
                    }
                }
            } catch (e) {} // Already gone, or the directory contains other files.
        }

        function saveFile(name, buffer) {
            if (!name || name === "." || name === ".." || name.includes("/") || name.includes("\0")) {
                return;
            }

            let path;
            try {
                const info = stat(root);
                if (!info) {
                    FS.mkdir(root);
                    drops.root = FS.lstat(root).ino;
                } else if (!FS.isDir(info.mode)) {
                    return;
                }

                // Give each file its own directory, even when several have the same name.
                let dir;
                do {
                    dir = root + "/" + drops.next++;
                } while (stat(dir));
                FS.mkdir(dir);
                paths.push([dir, FS.lstat(dir).ino]);

                path = dir + "/" + name;
                const stream = FS.open(path, "w");
                try {
                    paths.push([path, FS.lstat(path).ino]);
                    const bytes = new Uint8Array(buffer);
                    if (FS.write(stream, bytes, 0, bytes.length, 0) !== bytes.length) {
                        return;
                    }
                } finally {
                    FS.close(stream);
                }
            } catch (e) {
                return; // Skip this file if the filesystem is unavailable or the write failed.
            }
            sendString(_Emscripten_SendDragFileEvent, path);
        }

        // Serialize reads and subsequent drag events so each drop completes in FileList order.
        function dispatch() {
            if (dispatching) {
                return;
            }
            dispatching = true;
            try {
                while (data && !reader && queue.length) {
                    queue.shift()();
                }
            } finally {
                dispatching = false;
                // Let a throwing event watcher unwind before continuing the queue.
                if (data && !reader && queue.length) {
                    queueMicrotask(dispatch);
                }
            }
        }

        function readFile(file) {
            try {
                reader = new FileReader();
                reader.onloadend = function() {
                    if (!data) {
                        return;
                    }
                    try {
                        if (reader.result) {
                            saveFile(file.name, reader.result);
                        }
                    } finally {
                        reader = null;
                        // Finish unwinding this callback before the next event can throw.
                        queueMicrotask(dispatch);
                    }
                };
                reader.readAsArrayBuffer(file);
            } catch (e) {
                reader = null;
            }
        }

        function queuePosition(event) {
            const rect = target.getBoundingClientRect();
            if (rect.width > 0 && rect.height > 0) {
                const x = (event.clientX - rect.left) / rect.width;
                const y = (event.clientY - rect.top) / rect.height;
                queue.push(() => _Emscripten_SendDragEvent(data, x, y));
            }
        }

        function dragover(event) {
            event.preventDefault();
            dragging = true;
            queuePosition(event);
            dispatch();
        }

        function complete() {
            _Emscripten_SendDragCompleteEvent(data);
        }

        function drop(event) {
            event.preventDefault();
            if (!dragging) {
                queuePosition(event);
            }
            dragging = false;
            // DataTransfer is only readable during the drop event.
            const transfer = event.dataTransfer;
            if (transfer && transfer.types.includes("text/plain")) {
                const text = transfer.getData("text/plain");
                queue.push(() => sendString(_Emscripten_SendDragTextEvent, text));
            } else if (transfer && transfer.files) {
                for (const file of transfer.files) {
                    queue.push(() => readFile(file));
                }
            }
            queue.push(complete);
            dispatch();
        }

        function dragend(event) {
            event.preventDefault();
            if (dragging) {
                dragging = false;
                queue.push(complete);
                dispatch();
            }
        }

        target.addEventListener("dragover", dragover);
        target.addEventListener("drop", drop);
        target.addEventListener("dragend", dragend);
        target.addEventListener("dragleave", dragend);

        // Keep the original target even if the canvas is detached or replaced.
        drops.windows.set(data, function() {
            drops.windows.delete(data);
            data = null;
            target.removeEventListener("dragover", dragover);
            target.removeEventListener("drop", drop);
            target.removeEventListener("dragend", dragend);
            target.removeEventListener("dragleave", dragend);
            queue.length = 0;
            if (reader) {
                reader.onloadend = null;
                reader.abort();
            }
            while (paths.length) {
                removePath(...paths.pop());
            }
            if (!drops.windows.size) {
                if (drops.root !== undefined) {
                    removePath(root, drops.root);
                }
                delete SDL3.drops;
            }
        });
    }, data, data->canvas_id);
}

static void Emscripten_unset_drag_event_callbacks(SDL_WindowData *data)
{
    MAIN_THREAD_EM_ASM({
        const SDL3 = Module['SDL3'];
        const unset = SDL3.drops && SDL3.drops.windows.get(SDL3.JSVarToCPtr($0));
        if (unset) {
            unset();
        }
    }, data);
}

static const char *Emscripten_GetKeyboardTargetElement(const char *target)
{
    if (SDL_strcmp(target, "#none") == 0) {
        return NULL;
    } else if (SDL_strcmp(target, "#window") == 0) {
        return EMSCRIPTEN_EVENT_TARGET_WINDOW;
    } else if (SDL_strcmp(target, "#document") == 0) {
        return EMSCRIPTEN_EVENT_TARGET_DOCUMENT;
    } else if (SDL_strcmp(target, "#screen") == 0) {
        return EMSCRIPTEN_EVENT_TARGET_SCREEN;
    }

    return target;
}

void Emscripten_RegisterGlobalEventHandlers(SDL_VideoDevice *device)
{
    Emscripten_set_global_mouseup_callback(device);

    emscripten_set_focus_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, device, 0, Emscripten_HandleFocus);
    emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, device, 0, Emscripten_HandleFocus);

    emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, device, 0, Emscripten_HandlePointerLockChangeGlobal);

    emscripten_set_fullscreenchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, device, 0, Emscripten_HandleFullscreenChangeGlobal);

    SDL_AddHintCallback(SDL_HINT_ORIENTATIONS, Emscripten_OrientationsHintChanged, NULL);

    emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, device, 0, Emscripten_HandleResizeGlobal);
    emscripten_set_visibilitychange_callback(device, 0, Emscripten_HandleVisibilityChangeGlobal);
}

void Emscripten_UnregisterGlobalEventHandlers(SDL_VideoDevice *device)
{
    Emscripten_unset_global_mouseup_callback(device);

    emscripten_set_focus_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 0, NULL);
    emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 0, NULL);

    emscripten_set_pointerlockchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, NULL, 0, NULL);

    emscripten_set_fullscreenchange_callback(EMSCRIPTEN_EVENT_TARGET_DOCUMENT, NULL, 0, NULL);

    SDL_RemoveHintCallback(SDL_HINT_ORIENTATIONS, Emscripten_OrientationsHintChanged, NULL);

    emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 0, NULL);
    emscripten_set_visibilitychange_callback(NULL, 0, NULL);
}

EMSCRIPTEN_KEEPALIVE void Emscripten_HandleLockKeysCheck(SDL_WindowData *window_data, EM_BOOL capslock, EM_BOOL numlock, EM_BOOL scrolllock)
{
    const SDL_Keymod new_mods = (capslock ? SDL_KMOD_CAPS : 0) | (numlock ? SDL_KMOD_NUM : 0) | (scrolllock ? SDL_KMOD_SCROLL : 0);
    SDL_Keymod modstate = SDL_GetModState();
    if ((modstate & (SDL_KMOD_CAPS|SDL_KMOD_NUM|SDL_KMOD_SCROLL)) != new_mods) {
        modstate &= ~(SDL_KMOD_CAPS|SDL_KMOD_NUM|SDL_KMOD_SCROLL);
        modstate |= new_mods;
        SDL_SetModState(modstate);
    }
}

void Emscripten_RegisterEventHandlers(SDL_WindowData *data)
{
    const char *keyElement;

    // There is only one window and that window is the canvas
    emscripten_set_wheel_callback(data->canvas_id, data, 0, Emscripten_HandleWheel);

    emscripten_set_orientationchange_callback(data, 0, Emscripten_HandleOrientationChange);

    keyElement = Emscripten_GetKeyboardTargetElement(data->keyboard_element);
    if (keyElement) {
        // Emscripten's HTML5 helpers do not deduplicate `addEventListener` calls:
        // see `registerOrRemoveHandler` in `emscripten/src/lib/libhtml5.js`.
        //
        // If a previous SDL window already registered keyboard handlers on the same
        // target, the new registration would *stack* a second listener, causing every
        // browser keydown to fire `Emscripten_HandleKey` twice.
        //
        // The duplicate calls then produce two `SDL_EVENT_KEY_DOWN` events per physical
        // keypress (the second one with `repeat=true`, due to the keystate-based repeat
        // detection in `SDL_SendKeyboardKeyInternal`).
        //
        // We must clear any prior handler on this target before installing ours:
        emscripten_set_keydown_callback(keyElement, NULL, 0, NULL);
        emscripten_set_keyup_callback(keyElement, NULL, 0, NULL);
        emscripten_set_keypress_callback(keyElement, NULL, 0, NULL);

        MAIN_THREAD_EM_ASM_INT({
            var data = $0;
            // our keymod state can get confused in various ways (changed capslock when browser didn't have focus, etc), and you can't query the current
            //  state from the DOM, outside of a keyboard event, so catch keypresses globally and reset mod state if it's unexpectedly wrong. Best we can do.
            //  Note that this thing _only_ adjusts the lock keys if necessary; the real SDL keypress handling happens elsewhere.

            // Remove any prior listener first -- `addEventListener` does not deduplicate either.
            if (document.sdlEventHandlerLockKeysCheck) {
                document.removeEventListener("keydown", document.sdlEventHandlerLockKeysCheck);
            }

            document.sdlEventHandlerLockKeysCheck = function(event) {
                // don't try to adjust the state on the actual lock key presses; the normal key handler will catch that and adjust.
                if ((event.key != "CapsLock") && (event.key != "NumLock") && (event.key != "ScrollLock"))
                {
                    _Emscripten_HandleLockKeysCheck(Module['SDL3'].JSVarToCPtr(data), event.getModifierState("CapsLock"), event.getModifierState("NumLock"), event.getModifierState("ScrollLock"));
                }
            };
            document.addEventListener("keydown", document.sdlEventHandlerLockKeysCheck);
        }, data);
        emscripten_set_keydown_callback(keyElement, data, 0, Emscripten_HandleKey);
        emscripten_set_keyup_callback(keyElement, data, 0, Emscripten_HandleKey);
        emscripten_set_keypress_callback(keyElement, data, 0, Emscripten_HandleKeyPress);
    }

    emscripten_set_beforeunload_callback(data, Emscripten_HandleBeforeUnload);

    // !!! FIXME: currently Emscripten doesn't have a Pointer Events functions like emscripten_set_*_callback, but we should use those when they do:
    // !!! FIXME:  https://github.com/emscripten-core/emscripten/issues/7278#issuecomment-2280024621
    Emscripten_set_pointer_event_callbacks(data);

    // !!! FIXME: currently Emscripten doesn't have a Drop Events functions like emscripten_set_*_callback, but we should use those when they do:
    Emscripten_set_drag_event_callbacks(data);
}

void Emscripten_UnregisterEventHandlers(SDL_WindowData *data)
{
    const char *keyElement;

    // !!! FIXME: currently Emscripten doesn't have a Drop Events functions like emscripten_set_*_callback, but we should use those when they do:
    Emscripten_unset_drag_event_callbacks(data);

    // !!! FIXME: currently Emscripten doesn't have a Pointer Events functions like emscripten_set_*_callback, but we should use those when they do:
    // !!! FIXME:  https://github.com/emscripten-core/emscripten/issues/7278#issuecomment-2280024621
    Emscripten_unset_pointer_event_callbacks(data);
    if (mouse_touch_window_id == data->window->id) {
        mouse_touch_window_id = 0;
    }

    // only works due to having one window
    emscripten_set_wheel_callback(data->canvas_id, NULL, 0, NULL);

    emscripten_set_orientationchange_callback(NULL, 0, NULL);

    keyElement = Emscripten_GetKeyboardTargetElement(data->keyboard_element);
    if (keyElement) {
        emscripten_set_keydown_callback(keyElement, NULL, 0, NULL);
        emscripten_set_keyup_callback(keyElement, NULL, 0, NULL);
        emscripten_set_keypress_callback(keyElement, NULL, 0, NULL);
        MAIN_THREAD_EM_ASM_INT({
            document.removeEventListener("keydown", document.sdlEventHandlerLockKeysCheck);
        });
    }

    emscripten_set_beforeunload_callback(NULL, NULL);
}

#endif // SDL_VIDEO_DRIVER_EMSCRIPTEN
