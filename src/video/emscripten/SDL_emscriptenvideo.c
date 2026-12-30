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

#include <emscripten/threading.h>

#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"
#include "../../SDL_hints_c.h"

#include "SDL_emscriptenvideo.h"
#include "SDL_emscriptenopengles.h"
#include "SDL_emscriptenframebuffer.h"
#include "SDL_emscriptenevents.h"
#include "SDL_emscriptenmouse.h"
#include "SDL_emscriptenwgpu.h"

#if defined(SDL_VIDEO_OPENGL_ES2) && !defined(__EMSCRIPTEN_PTHREADS__)
#include <GLES2/gl2.h>
#endif

#define EMSCRIPTENVID_DRIVER_NAME "emscripten"

// Initialization/Query functions
static bool Emscripten_VideoInit(SDL_VideoDevice *_this);
static bool Emscripten_SetDisplayMode(SDL_VideoDevice *_this, SDL_VideoDisplay *display, SDL_DisplayMode *mode);
static void Emscripten_VideoQuit(SDL_VideoDevice *_this);
static bool Emscripten_GetDisplayUsableBounds(SDL_VideoDevice *_this, SDL_VideoDisplay *display, SDL_Rect *rect);

static bool Emscripten_CreateWindow(SDL_VideoDevice *_this, SDL_Window *window, SDL_PropertiesID create_props);
static void Emscripten_SetWindowSize(SDL_VideoDevice *_this, SDL_Window *window);
static void Emscripten_ShowWindow(SDL_VideoDevice *_this, SDL_Window *window);
static void Emscripten_HideWindow(SDL_VideoDevice *_this, SDL_Window *window);
static void Emscripten_SetWindowResizable(SDL_VideoDevice *_this, SDL_Window * window, bool resizable);
static void Emscripten_GetWindowSizeInPixels(SDL_VideoDevice *_this, SDL_Window *window, int *w, int *h);
static void Emscripten_DestroyWindow(SDL_VideoDevice *_this, SDL_Window *window);
static SDL_FullscreenResult Emscripten_SetWindowFullscreen(SDL_VideoDevice *_this, SDL_Window *window, SDL_VideoDisplay *display, SDL_FullscreenOp fullscreen);
static void Emscripten_PumpEvents(SDL_VideoDevice *_this);
static void Emscripten_SetWindowTitle(SDL_VideoDevice *_this, SDL_Window *window);
static bool Emscripten_SetWindowIcon(SDL_VideoDevice *_this, SDL_Window *window, SDL_Surface *icon);
static bool Emscripten_SetWindowFillDocument(SDL_VideoDevice *_this, SDL_Window *window, bool fill);

SDL_Window *Emscripten_fill_document_window = NULL;

static bool pumpevents_has_run = false;
static int pending_swap_interval = -1;

// Emscripten driver bootstrap functions

static void Emscripten_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device);
}

static SDL_SystemTheme Emscripten_GetSystemTheme(void)
{
    /* Technically, light theme can mean explicit light theme or no preference.
       https://developer.mozilla.org/en-US/docs/Web/CSS/@media/prefers-color-scheme#syntax */

    int theme_code = MAIN_THREAD_EM_ASM_INT({
        if (!window.matchMedia) {
            return -1;
        }

        if (window.matchMedia('(prefers-color-scheme: light)').matches) {
            return 0;
        }

        if (window.matchMedia('(prefers-color-scheme: dark)').matches) {
            return 1;
        }

        return -1;
    });

    switch (theme_code) {
    case 0:
        return SDL_SYSTEM_THEME_LIGHT;

    case 1:
        return SDL_SYSTEM_THEME_DARK;

    default:
        return SDL_SYSTEM_THEME_UNKNOWN;
    }
}

static void Emscripten_ListenSystemTheme(void)
{
    MAIN_THREAD_EM_ASM({
        if (window.matchMedia) {
            var SDL3 = Module['SDL3'];

            SDL3.eventHandlerThemeChanged = function(event) {
                _Emscripten_SendSystemThemeChangedEvent();
            };

            SDL3.themeChangedMatchMedia = window.matchMedia('(prefers-color-scheme: dark)');
            SDL3.themeChangedMatchMedia.addEventListener('change', SDL3.eventHandlerThemeChanged);
        }
    });
}

static void Emscripten_UnlistenSystemTheme(void)
{
    MAIN_THREAD_EM_ASM({
        if (typeof(Module['SDL3']) !== 'undefined') {
            var SDL3 = Module['SDL3'];

            SDL3.themeChangedMatchMedia.removeEventListener('change', SDL3.eventHandlerThemeChanged);
            SDL3.themeChangedMatchMedia = undefined;
            SDL3.eventHandlerThemeChanged = undefined;
        }
    });
}

EMSCRIPTEN_KEEPALIVE void Emscripten_SendSystemThemeChangedEvent(void)
{
    SDL_SetSystemTheme(Emscripten_GetSystemTheme());
}

static SDL_VideoDevice *Emscripten_CreateDevice(void)
{
    SDL_VideoDevice *device;

    // Initialize all variables that we clean on shutdown
    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (!device) {
        return NULL;
    }

    /* Firefox sends blur event which would otherwise prevent full screen
     * when the user clicks to allow full screen.
     * See https://bugzilla.mozilla.org/show_bug.cgi?id=1144964
     */
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");

    // Set the function pointers
    device->VideoInit = Emscripten_VideoInit;
    device->VideoQuit = Emscripten_VideoQuit;
    device->GetDisplayUsableBounds = Emscripten_GetDisplayUsableBounds;
    device->SetDisplayMode = Emscripten_SetDisplayMode;

    // Only the browser knows when fullscreen takes effect and what size
    // the canvas will have. Don't report the desktop over the old backing.
    device->device_caps = VIDEO_DEVICE_CAPS_SENDS_FULLSCREEN_DIMENSIONS;
    device->PumpEvents = Emscripten_PumpEvents;

    device->CreateSDLWindow = Emscripten_CreateWindow;
    device->SetWindowTitle = Emscripten_SetWindowTitle;
    device->SetWindowIcon = Emscripten_SetWindowIcon;
    /*device->SetWindowPosition = Emscripten_SetWindowPosition;*/
    device->SetWindowSize = Emscripten_SetWindowSize;
    device->SetWindowResizable = Emscripten_SetWindowResizable;
    device->ShowWindow = Emscripten_ShowWindow;
    device->HideWindow = Emscripten_HideWindow;
    /*device->RaiseWindow = Emscripten_RaiseWindow;
    device->MaximizeWindow = Emscripten_MaximizeWindow;
    device->MinimizeWindow = Emscripten_MinimizeWindow;
    device->RestoreWindow = Emscripten_RestoreWindow;
    device->SetWindowMouseGrab = Emscripten_SetWindowMouseGrab;*/
    device->GetWindowSizeInPixels = Emscripten_GetWindowSizeInPixels;
    device->DestroyWindow = Emscripten_DestroyWindow;
    device->SetWindowFullscreen = Emscripten_SetWindowFullscreen;
    device->SetWindowFillDocument = Emscripten_SetWindowFillDocument;

    device->CreateWindowFramebuffer = Emscripten_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = Emscripten_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = Emscripten_DestroyWindowFramebuffer;

#ifdef SDL_VIDEO_OPENGL_ES2
    device->GL_LoadLibrary = Emscripten_GLES_LoadLibrary;
    device->GL_GetProcAddress = Emscripten_GLES_GetProcAddress;
    device->GL_UnloadLibrary = Emscripten_GLES_UnloadLibrary;
    device->GL_CreateContext = Emscripten_GLES_CreateContext;
    device->GL_MakeCurrent = Emscripten_GLES_MakeCurrent;
    device->GL_SetSwapInterval = Emscripten_GLES_SetSwapInterval;
    device->GL_GetSwapInterval = Emscripten_GLES_GetSwapInterval;
    device->GL_SwapWindow = Emscripten_GLES_SwapWindow;
    device->GL_DestroyContext = Emscripten_GLES_DestroyContext;
#endif

#ifdef SDL_VIDEO_WEBGPU
    device->WGPU_CreateSurface = Emscripten_WGPU_CreateSurface;
    device->WGPU_DestroySurface = Emscripten_WGPU_DestroySurface;
#endif

    device->free = Emscripten_DeleteDevice;

    Emscripten_ListenSystemTheme();
    device->system_theme = Emscripten_GetSystemTheme();

    return device;
}

static bool Emscripten_ShowMessagebox(const SDL_MessageBoxData *messageboxdata, int *buttonID) {
    if (emscripten_has_asyncify() && SDL_GetHintBoolean(SDL_HINT_EMSCRIPTEN_ASYNCIFY, true)) {
        char dialog_background[32];
        char dialog_color[32];
        char button_border[32];
        char button_background[32];
        char button_hovered[32];

        if (messageboxdata->colorScheme) {
            SDL_MessageBoxColor color = messageboxdata->colorScheme->colors[SDL_MESSAGEBOX_COLOR_BACKGROUND];
            SDL_snprintf(dialog_background, sizeof(dialog_background), "rgb(%u, %u, %u)", color.r, color.g, color.b);

            color = messageboxdata->colorScheme->colors[SDL_MESSAGEBOX_COLOR_TEXT];
            SDL_snprintf(dialog_color, sizeof(dialog_color), "rgb(%u, %u, %u)", color.r, color.g, color.b);

            color = messageboxdata->colorScheme->colors[SDL_MESSAGEBOX_COLOR_BUTTON_BORDER];
            SDL_snprintf(button_border, sizeof(button_border), "rgb(%u, %u, %u)", color.r, color.g, color.b);

            color = messageboxdata->colorScheme->colors[SDL_MESSAGEBOX_COLOR_BUTTON_BACKGROUND];
            SDL_snprintf(button_background, sizeof(button_background), "rgb(%u, %u, %u)", color.r, color.g, color.b);

            color = messageboxdata->colorScheme->colors[SDL_MESSAGEBOX_COLOR_BUTTON_SELECTED];
            SDL_snprintf(button_hovered, sizeof(button_hovered), "rgb(%u, %u, %u)", color.r, color.g, color.b);
        } else {
            SDL_zero(dialog_background);
            SDL_zero(dialog_color);
            SDL_zero(button_border);
            SDL_zero(button_background);
            SDL_zero(button_hovered);
        }

        // TODO: Handle parent window when multiple windows can be added in Emscripten builds
        char dialog_id[64];
        SDL_snprintf(dialog_id, sizeof(dialog_id), "SDL3_messagebox_%u", SDL_rand_bits());
        EM_ASM({
            var title = UTF8ToString($0);
            var message = UTF8ToString($1);
            var background = UTF8ToString($2);
            var color = UTF8ToString($3);
            var id = UTF8ToString($4);

            // Dialogs are always put in the front of the DOM
            var dialog = document.createElement("dialog");
            // Set class to allow for CSS selectors
            dialog.classList.add("SDL3_messagebox");
            dialog.id = id;
            dialog.style.color = color;
            dialog.style.backgroundColor = background;
            document.body.append(dialog);

            var h1 = document.createElement("h1");
            h1.innerText = title;
            dialog.append(h1);

            var p = document.createElement("p");
            p.innerText = message;
            dialog.append(p);

            dialog.showModal();
        }, messageboxdata->title, messageboxdata->message, dialog_background, dialog_color, dialog_id);

        int i;
        for (i = 0; i < messageboxdata->numbuttons; ++i) {
            SDL_MessageBoxButtonData button = messageboxdata->buttons[i];

            const int created = EM_ASM_INT({
                    var dialog_id = UTF8ToString($0);
                    var text = UTF8ToString($1);
                    var responseId = $2;
                    var clickOnReturn = $3;
                    var clickOnEscape = $4;
                    var border = UTF8ToString($5);
                    var background = UTF8ToString($6);
                    var hovered = UTF8ToString($7);

                    var dialog = document.getElementById(dialog_id);
                    if (!dialog) {
                        return false;
                    }

                    var button = document.createElement("button");
                    button.innerText = text;
                    button.style.borderColor = border;
                    button.style.backgroundColor = background;

                    dialog.addEventListener('keydown', function(e) {
                        if (clickOnReturn && e.key === "Enter") {
                            e.preventDefault();
                            button.click();
                        } else if (clickOnEscape && e.key === "Escape") {
                            e.preventDefault();
                            button.click();
                        }
                    });
                    dialog.addEventListener('cancel', function(e){
                        e.preventDefault();
                    });

                    button.onmouseenter = function(e){
                        button.style.backgroundColor = hovered;
                    };
                    button.onmouseleave = function(e){
                        button.style.backgroundColor = background;
                    };
                    button.onclick = function(e) {
                        dialog.close(responseId);
                    };

                    dialog.append(button);
                    return true;
                },
                dialog_id,
                button.text,
                button.buttonID,
                button.flags & SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT,
                button.flags & SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT,
                button_border,
                button_background,
                button_hovered
            );

            if (!created) {
                return false;
            }
        }

        while (true) {
            // give back control to browser for screen refresh
            emscripten_sleep(0);

            const int dialog_open = EM_ASM_INT({
                var dialog_id = UTF8ToString($0);

                var dialog = document.getElementById(dialog_id);
                if (!dialog) {
                    return false;
                }
                return dialog.open;
            }, dialog_id);

            if (dialog_open) {
                continue;
            }

            *buttonID = EM_ASM_INT({
                var dialog_id = UTF8ToString($0);
                var dialog = document.getElementById(dialog_id);
                if (!dialog) {
                    return 0;
                }
                try
                {
                    return parseInt(dialog.returnValue);
                }
                catch(e)
                {
                    return 0;
                }
            }, dialog_id);
            break;
        }

    } else {
        // Cannot add elements to DOM and block without Asyncify. So, fall back to the alert function.
        EM_ASM({
            alert(UTF8ToString($0) + "\n\n" + UTF8ToString($1));
        }, messageboxdata->title, messageboxdata->message);
    }
    return true;
}

VideoBootStrap Emscripten_bootstrap = {
    EMSCRIPTENVID_DRIVER_NAME, "SDL emscripten video driver",
    Emscripten_CreateDevice,
    Emscripten_ShowMessagebox,
    false
};

static void Emscripten_PrepareCanvasStyles(void)
{
    MAIN_THREAD_EM_ASM({
        const SDL3 = Module['SDL3'];
        if (SDL3.overrideStyles) {
            return;
        }

        // Set properties one at a time. Restoring cssText could lose a
        // shorthand that uses CSS variables.
        SDL3.overrideStyles = (style, values, priority) => {
            const saved = values.map(([name, value]) => {
                const original = [name, style.getPropertyValue(name), style.getPropertyPriority(name)];
                style.setProperty(name, value, priority);
                return ({ name, original, value: style.getPropertyValue(name) });
            });
            return () => {
                for (const { name, original, value } of saved) {
                    // Leave subsequent edits by the page alone.
                    if (style.getPropertyValue(name) === value && style.getPropertyPriority(name) === priority) {
                        style.setProperty(...original);
                    }
                }
            };
        };

        // Run a callback on the final layout. Size transitions would give
        // it a frame in the middle, but other effects can keep running.
        SDL3.withFinalLayout = (canvas, callback) => {
            // Let pending style changes start their transitions first.
            canvas.getBoundingClientRect();
            const names = canvas.style.getPropertyValue("transition") ? (["transition"]) : (["transition-duration", "transition-delay"]);
            const restore = SDL3.overrideStyles(canvas.style, names.map((name) => [name, "0s"]), "important");
            try {
                for (const animation of canvas.getAnimations()) {
                    if (/width|height|size|ratio|padding|flex/.test(animation.transitionProperty)) {
                        animation.finish();
                    }
                }
                return callback();
            } finally {
                canvas.getBoundingClientRect();
                restore();
            }
        };

        SDL3.restoreCanvasStyles = (canvas) => {
            if (canvas.SDL3_restore_styles) {
                canvas.SDL3_restore_styles();
                delete canvas.SDL3_restore_styles;
            }
        };

        // Lay the canvas out as if its backing store had this size. The
        // pixel density, rounding and the previous owner of a shared
        // canvas can then never affect the page. Returns false if the page
        // or an older browser doesn't allow it.
        SDL3.setLayoutSize = (canvas, w, h) => {
            SDL3.restoreCanvasStyles(canvas);
            const css = getComputedStyle(canvas);
            if (!("containIntrinsicWidth" in canvas.style) || (/size|strict/.test(css.contain) && css.containIntrinsicWidth !== "none")) {
                return false;
            }
            const values = ([
                ["contain", css.contain === "none" ? "size" : "strict"],
                ["contain-intrinsic-width", w + "px"],
                ["contain-intrinsic-height", h + "px"]
            ]);
            if (css.aspectRatio.startsWith("auto")) {
                values.push(["aspect-ratio", "auto " + w + " / " + h]);
            }
            canvas.SDL3_restore_styles = SDL3.overrideStyles(canvas.style, values, "important");
            return true;
        };
    });
}

bool Emscripten_VideoInit(SDL_VideoDevice *_this)
{
    SDL_DisplayMode mode;

    // Use a fake 32-bpp desktop mode
    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_RGBA32;
    emscripten_get_screen_size(&mode.w, &mode.h);
    mode.pixel_density = emscripten_get_device_pixel_ratio();

    if (SDL_AddBasicVideoDisplay(&mode) == 0) {
        return false;
    }

    Emscripten_InitMouse();
    Emscripten_PrepareCanvasStyles();

    // Assume we have a mouse and keyboard
    SDL_AddKeyboard(SDL_DEFAULT_KEYBOARD_ID, NULL);
    SDL_AddMouse(SDL_DEFAULT_MOUSE_ID, NULL);

    Emscripten_RegisterGlobalEventHandlers(_this);

    // We're done!
    return true;
}

static bool Emscripten_SetDisplayMode(SDL_VideoDevice *_this, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    // can't do this
    return true;
}

static void Emscripten_VideoQuit(SDL_VideoDevice *_this)
{
    Emscripten_UnregisterGlobalEventHandlers(_this);
    Emscripten_QuitMouse();
    Emscripten_UnlistenSystemTheme();
    pumpevents_has_run = false;
    pending_swap_interval = -1;
}

static bool Emscripten_GetDisplayUsableBounds(SDL_VideoDevice *_this, SDL_VideoDisplay *display, SDL_Rect *rect)
{
    if (rect) {
        rect->x = 0;
        rect->y = 0;
        rect->w = MAIN_THREAD_EM_ASM_INT({
            return window.innerWidth;
        });
        rect->h = MAIN_THREAD_EM_ASM_INT({
            return window.innerHeight;
        });
    }
    return true;
}

bool Emscripten_ShouldSetSwapInterval(int interval)
{
    if (!pumpevents_has_run) {
        pending_swap_interval = interval;
        return false;
    }
    return true;
}

int Emscripten_GetPendingSwapInterval(void)
{
    return pending_swap_interval;
}

static void Emscripten_PumpEvents(SDL_VideoDevice *_this)
{
    if (!pumpevents_has_run) {
        // we assume you've set a mainloop by the time you've called pumpevents, so we delay initial SetInterval changes until then.
        // otherwise you'll get a warning on the javascript console.
        pumpevents_has_run = true;
#ifdef SDL_VIDEO_OPENGL_ES2
        if (pending_swap_interval >= 0) {
            Emscripten_GLES_SetSwapInterval(_this, pending_swap_interval);
            pending_swap_interval = -1;
        }
#endif
    }

    // Revealing a canvas doesn't necessarily resize the browser window.
    for (SDL_Window *window = _this->windows; window; window = window->next) {
        SDL_WindowData *data = window->internal;
        if (!data || !data->owns_canvas || (window->flags & SDL_WINDOW_HIDDEN)) {
            continue;
        }
        const bool check_layout = data->size_state == CANVAS_WAITING_FOR_LAYOUT &&
                                  ((window->flags & SDL_WINDOW_FULLSCREEN) ? data->fullscreen_on_parent : !(window->flags & SDL_WINDOW_FILL_DOCUMENT));
        if (data->fullscreen_size_pending || check_layout) {
            data->fullscreen_size_pending = false;
            Emscripten_UpdateCanvasSize(data, NULL);
        }
    }
}

EMSCRIPTEN_KEEPALIVE void requestFullscreenThroughSDL(SDL_Window *window)
{
    SDL_SetWindowFullscreen(window, true);
}

// 0 for windowed, 1 for a fullscreen parent, 2 for a fullscreen canvas.
static int Emscripten_GetCanvasFullscreenState(SDL_WindowData *data)
{
    return MAIN_THREAD_EM_ASM_INT({
        const active = document.fullscreenElement || document.webkitFullscreenElement;
        const canvas = document.querySelector(UTF8ToString($0));
        return active && active.contains(canvas) ? (active === canvas ? 2 : 1) : 0;
    }, data->canvas_id);
}

// Measure the canvas in CSS pixels. Fails while it has no layout.
bool Emscripten_GetCanvasCSSSize(SDL_WindowData *data, double *w, double *h)
{
    double size[2];
    if (!MAIN_THREAD_EM_ASM_INT({
        const canvas = document.querySelector(UTF8ToString($0));
        if (!canvas) {
            return 0;
        }
        const rect = Module['SDL3'].withFinalLayout(canvas, () => canvas.getBoundingClientRect());
        const index = Module['SDL3'].CPtrToHeap32Index($1) / 2;
        HEAPF64[index] = rect.width;
        HEAPF64[index + 1] = rect.height;
        return rect.width >= 0.5 && rect.height >= 0.5 ? 1 : 0;
    }, data->canvas_id, size)) {
        return false;
    }
    *w = size[0];
    *h = size[1];
    return true;
}

bool Emscripten_DetectCanvasSize(SDL_WindowData *data, double *w, double *h)
{
    // Measure the page's layout and check fullscreen in one browser task.
    // On a worker, a fullscreen transition between calls could overwrite
    // the windowed size.
    double size[2];
    const int external = MAIN_THREAD_EM_ASM_INT({
        const canvas = document.querySelector(UTF8ToString($0));
        if (!canvas) {
            return -1;
        }
        const SDL3 = Module['SDL3'];
        const active = document.fullscreenElement || document.webkitFullscreenElement;
        // The browser stretches a fullscreen canvas. A child of a
        // fullscreen element can still have an intrinsic size.
        const pageSize = active && active.contains(canvas) ? 2 : 1;
        const styled = !!canvas.SDL3_restore_styles;
        return SDL3.withFinalLayout(canvas, () => {
            const intrinsic = active !== canvas && SDL3.setLayoutSize(canvas, $2, $3);
            const rect = canvas.getBoundingClientRect();
            if (rect.width < 0.5 || rect.height < 0.5) {
                return -1;
            }
            const index = SDL3.CPtrToHeap32Index($1) / 2;
            HEAPF64[index] = rect.width;
            HEAPF64[index + 1] = rect.height;
            if (active !== canvas && !("containIntrinsicWidth" in canvas.style)) {
                return Math.round(rect.width) !== canvas.width || Math.round(rect.height) !== canvas.height ? pageSize : 0;
            }
            if (!intrinsic) {
                return pageSize;
            }

            // A percentage or keyword can still depend on the size of the
            // canvas. Shrink its intrinsic size by a pixel along each axis
            // and see if the layout follows all the way. The page sizes the
            // axes that stay the same or share their space with a neighbor.
            // Resizing the backing store would clear pixels.
            const css = getComputedStyle(canvas);
            const inset = (...edges) => css.boxSizing === "border-box" ? edges.reduce((sum, edge) => sum + parseFloat(css[edge]), 0) : 0;
            const current = [
                parseFloat(css.width) - inset("paddingLeft", "paddingRight", "borderLeftWidth", "borderRightWidth"),
                parseFloat(css.height) - inset("paddingTop", "paddingBottom", "borderTopWidth", "borderBottomWidth")
            ];
            const measure = (width, height) => {
                const restore = SDL3.overrideStyles(canvas.style, [
                    ["contain", "size"],
                    ["contain-intrinsic-width", width + "px"],
                    ["contain-intrinsic-height", height + "px"],
                    ["aspect-ratio", "auto"],
                    ["box-sizing", "content-box"],
                    ["min-width", "0"],
                    ["min-height", "0"]
                ], "important");
                const result = [parseFloat(css.width), parseFloat(css.height)];
                restore();
                return result;
            };
            // A limit would hide the difference. Without the minimums, the
            // canvas may first have to shrink to fit its container.
            const [width, height] = measure(...measure(...current));
            const smaller = [Math.max(width - 1, width / 2), Math.max(height - 1, height / 2)];
            const fixedWidth = measure(smaller[0], height)[0] > smaller[0] + 0.1;
            const fixedHeight = measure(width, smaller[1])[1] > smaller[1] + 0.1;
            if (fixedWidth || fixedHeight) {
                return pageSize;
            }
            // Emscripten_SetCanvasSize() runs in a later browser task on a
            // worker. Don't show a frame with styles that it will remove.
            if (!styled && (!$4 || window.devicePixelRatio === 1)) {
                SDL3.restoreCanvasStyles(canvas);
            }
            return 0;
        });
    }, data->canvas_id, size, data->requested_width, data->requested_height, (int)((data->window->flags & SDL_WINDOW_HIGH_PIXEL_DENSITY) != 0));

    if (external < 0) {
        data->size_state = CANVAS_WAITING_FOR_LAYOUT;
        return false;
    }
    *w = size[0];
    *h = size[1];
    data->external_size = (external == 1);
    if (external == 2) {
        // Fullscreen styles do not define the windowed size.
        data->size_state = CANVAS_FULLSCREEN_CSS;
        return true;
    }
    data->size_state = CANVAS_SIZE_KNOWN;
    if (!data->external_size) {
        // A CSS maximum scales the canvas without changing its resolution.
        *w = data->requested_width;
        *h = data->requested_height;
    }
    data->non_fill_document_width = *w;
    data->non_fill_document_height = *h;
    return true;
}

void Emscripten_SetCanvasSize(SDL_WindowData *data, double w, double h)
{
    // Scale the original CSS dimensions before rounding to whole pixels.
    const int pixel_w = SDL_max(1, (int)SDL_lround(w * data->pixel_ratio));
    const int pixel_h = SDL_max(1, (int)SDL_lround(h * data->pixel_ratio));
    int current_w, current_h;
    // Keep each window's own pixel size while a peer controls the canvas.
    data->pixel_w = pixel_w;
    data->pixel_h = pixel_h;
    if (!data->owns_canvas) {
        return;
    }
    const bool have_size = (emscripten_get_canvas_element_size(data->canvas_id, &current_w, &current_h) == EMSCRIPTEN_RESULT_SUCCESS);

    // Assigning even the same dimensions clears the canvas.
    if (!have_size || current_w != pixel_w || current_h != pixel_h) {
        emscripten_set_canvas_element_size(data->canvas_id, pixel_w, pixel_h);
#if defined(SDL_VIDEO_OPENGL_ES2) && !defined(__EMSCRIPTEN_PTHREADS__)
        // Only the pthread SDK updates a full-canvas viewport on resize.
        // Leave custom viewports and offscreen framebuffers alone.
        if (have_size && data->gl_context && SDL_GL_GetCurrentContext() == data->gl_context) {
            GLint viewport[4], framebuffer;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
            glGetIntegerv(GL_VIEWPORT, viewport);
            if (!framebuffer && !viewport[0] && !viewport[1] && viewport[2] == current_w && viewport[3] == current_h) {
                glViewport(0, 0, pixel_w, pixel_h);
            }
        }
#endif
    }

    if ((data->window->flags & SDL_WINDOW_FULLSCREEN) && !data->fullscreen_on_parent) {
        return;  // The browser sizes a fullscreen canvas.
    }
    // Without any scaling, the backing store already has the right size.
    const bool fill = data->window == Emscripten_fill_document_window;
    const bool natural = !fill && !data->external_size && data->size_state == CANVAS_SIZE_KNOWN;
    const bool scaled = natural && data->pixel_ratio != 1.0;
    MAIN_THREAD_EM_ASM({
        const canvas = document.querySelector(UTF8ToString($0));
        if (!canvas) {
            return;
        }
        const SDL3 = Module['SDL3'];
        SDL3.withFinalLayout(canvas, () => {
            if ($3 && SDL3.setLayoutSize(canvas, $5, $6)) {
                return;
            }
            SDL3.restoreCanvasStyles(canvas);
            if ($4) {
                canvas.SDL3_restore_styles = SDL3.overrideStyles(canvas.style, [["width", $1 + "px"], ["height", $2 + "px"]], "");
            }
        });
    }, data->canvas_id, w, h, (int)(!fill && (!natural || scaled)), (int)(fill || scaled), data->requested_width, data->requested_height);
}

static void Emscripten_RestoreCanvasSize(SDL_WindowData *data)
{
    if (data->window->flags & SDL_WINDOW_HIGH_PIXEL_DENSITY) {
        data->pixel_ratio = emscripten_get_device_pixel_ratio();
    }
    // Viewport-relative CSS may have changed while the canvas filled the screen.
    if (data->window->flags & SDL_WINDOW_RESIZABLE) {
        double w, h;
        if (Emscripten_DetectCanvasSize(data, &w, &h)) {
            Emscripten_SetCanvasSize(data, w, h);
            return;
        }
    }
    Emscripten_SetCanvasSize(data, data->non_fill_document_width, data->non_fill_document_height);
}

static bool Emscripten_SetWindowFillDocument(SDL_VideoDevice *_this, SDL_Window *window, bool fill)
{
    SDL_WindowData *wdata = window->internal;

    if (fill && Emscripten_fill_document_window && (Emscripten_fill_document_window != window)) {
        return SDL_SetError("Only one fill-document window allowed at a time.");
    }

    // A hidden peer must not change the active window's backing or page layout.
    if (!wdata->owns_canvas) {
        return true;
    }

    // fill_document takes up the entire page and resizes as the browser window resizes.
    if (fill) {
        Emscripten_fill_document_window = window;

        const int w = MAIN_THREAD_EM_ASM_INT({ return window.innerWidth; });
        const int h = MAIN_THREAD_EM_ASM_INT({ return window.innerHeight; });

        MAIN_THREAD_EM_ASM({
            var canvas = document.querySelector(UTF8ToString($0));
            canvas.SDL3_original_position = canvas.style.position;
            canvas.SDL3_original_top = canvas.style.top;
            canvas.SDL3_original_left = canvas.style.left;

            // hide everything on the page that isn't the canvas.
            var div = document.createElement('div');
            div.id = 'SDL3_fill_document_background_elements';

            div.SDL3_canvas = canvas;
            div.SDL3_placeholder = document.createComment("SDL canvas");
            canvas.replaceWith(div.SDL3_placeholder);
            while (document.body.firstChild) {
                div.appendChild(document.body.firstChild);
            }
            document.body.appendChild(div);
            div.style.display = 'none';
            document.body.appendChild(canvas);
            canvas.style.position = 'fixed';
            canvas.style.top = '0';
            canvas.style.left = '0';
        }, wdata->canvas_id);

        if (w > 0 && h > 0) {
            Emscripten_SetCanvasSize(wdata, w, h);
            SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_RESIZED, w, h);
        }
    } else {
        const bool transitioning = (Emscripten_fill_document_window == window);
        if (transitioning) {
            MAIN_THREAD_EM_ASM({
                // if we had previously hidden everything behind a fill_document window, put it back.
                var div = document.getElementById('SDL3_fill_document_background_elements');
                if (div) {
                    div.SDL3_placeholder.replaceWith(div.SDL3_canvas);
                    while (div.firstChild) {
                        document.body.insertBefore(div.firstChild, div);
                    }
                    div.SDL3_canvas.style.position = div.SDL3_canvas.SDL3_original_position;
                    div.SDL3_canvas.style.top = div.SDL3_canvas.SDL3_original_top;
                    div.SDL3_canvas.style.left = div.SDL3_canvas.SDL3_original_left;
                    div.remove();
                }
            });
            Emscripten_fill_document_window = NULL;
            Emscripten_RestoreCanvasSize(wdata);
            SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_RESIZED, (int)SDL_lround(wdata->non_fill_document_width), (int)SDL_lround(wdata->non_fill_document_height));
        } else {
            Emscripten_SetCanvasSize(wdata, wdata->non_fill_document_width, wdata->non_fill_document_height);
        }
    }

    return true;
}

static bool Emscripten_SameCanvas(const char *a, const char *b)
{
    if (SDL_strcmp(a, b) == 0) {
        return true;
    }
    // Different selectors can resolve to the same canvas.
    return MAIN_THREAD_EM_ASM_INT({
        const canvas = document.querySelector(UTF8ToString($0));
        return !!canvas && canvas === document.querySelector(UTF8ToString($1));
    }, a, b) != 0;
}

static SDL_WindowData *Emscripten_FindCanvasPeer(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowData *peer = NULL;
    for (SDL_Window *other = _this->windows; other; other = other->next) {
        if (other != window && other->internal && Emscripten_SameCanvas(other->internal->canvas_id, window->internal->canvas_id)) {
            if (other->internal->owns_canvas) {
                return other->internal;
            }
            // The newest visible window is first in the list.
            if (!peer || (peer->window->flags & SDL_WINDOW_HIDDEN)) {
                peer = other->internal;
            }
        }
    }
    return peer;
}

#ifdef __EMSCRIPTEN_PTHREADS__
// A proxy to the browser thread for every pixel query can stall a worker.
// Only touch a static generation counter from the observer, never the window.
static SDL_AtomicInt canvas_size_generation;
#endif

static bool Emscripten_CreateWindow(SDL_VideoDevice *_this, SDL_Window *window, SDL_PropertiesID props)
{
    SDL_WindowData *wdata;
    const char *selector;

    bool fill_document = ((window->flags & SDL_WINDOW_FILL_DOCUMENT) != 0);
    if (fill_document && Emscripten_fill_document_window) {
        fill_document = false;  // only one allowed at a time.
        window->flags &= ~SDL_WINDOW_FILL_DOCUMENT;   // !!! FIXME: should this fail instead?
    }

    // Allocate window internal data
    wdata = (SDL_WindowData *)SDL_calloc(1, sizeof(SDL_WindowData));
    if (!wdata) {
        return false;
    }

    wdata->queued_fullscreen_request = -1;

    selector = SDL_GetHint(SDL_HINT_EMSCRIPTEN_CANVAS_SELECTOR);
    if (!selector || !*selector) {
        selector = SDL_GetStringProperty(props, SDL_PROP_WINDOW_CREATE_EMSCRIPTEN_CANVAS_ID_STRING, "#canvas");
    }
    wdata->canvas_id = SDL_strdup(selector);

    selector = SDL_GetHint(SDL_HINT_EMSCRIPTEN_KEYBOARD_ELEMENT);
    if (!selector || !*selector) {
        selector = SDL_GetStringProperty(props, SDL_PROP_WINDOW_CREATE_EMSCRIPTEN_KEYBOARD_ELEMENT_STRING, "#window");
    }
    wdata->keyboard_element = SDL_strdup(selector);

    if (window->flags & SDL_WINDOW_HIGH_PIXEL_DENSITY) {
        wdata->pixel_ratio = emscripten_get_device_pixel_ratio();
    } else {
        wdata->pixel_ratio = 1.0f;
    }

    wdata->window = window;
    window->internal = wdata;
    // A window created fullscreen already has the desktop dimensions.
    wdata->requested_width = window->windowed.w;
    wdata->requested_height = window->windowed.h;
    wdata->non_fill_document_width = wdata->requested_width;
    wdata->non_fill_document_height = wdata->requested_height;

    // Leave a shared canvas alone, and measure it once this window owns it.
    SDL_WindowData *peer = Emscripten_FindCanvasPeer(_this, window);
    if (peer) {
        wdata->external_size = peer->external_size;
        wdata->size_state = CANVAS_WAITING_FOR_LAYOUT;
        if (peer->external_size) {
            wdata->non_fill_document_width = peer->non_fill_document_width;
            wdata->non_fill_document_height = peer->non_fill_document_height;
        }
    } else {
        double w, h;
        Emscripten_DetectCanvasSize(wdata, &w, &h);
    }
    window->w = (int)SDL_lround(wdata->non_fill_document_width);
    window->h = (int)SDL_lround(wdata->non_fill_document_height);

#ifdef __EMSCRIPTEN_PTHREADS__
    if (!emscripten_is_main_browser_thread()) {
        wdata->watching_size = MAIN_THREAD_EM_ASM_INT({
            const canvas = document.querySelector(UTF8ToString($0));
            if (!canvas || canvas.controlTransferredOffscreen || typeof MutationObserver === "undefined") {
                return 0;
            }
            const SDL3 = Module['SDL3'];
            const observers = SDL3.sizeObservers || (SDL3.sizeObservers = new Map());
            const index = SDL3.CPtrToHeap32Index($2);
            const observer = new MutationObserver(() => Atomics.add(HEAP32, index, 1));
            observer.observe(canvas, { attributes: true, attributeFilter: ["width", "height"] });
            observers.set($1, observer);
            return 1;
        }, wdata->canvas_id, window->id, &canvas_size_generation.value) != 0;
    }
#endif

    // A second window takes over the shared canvas only when shown.
    if (peer) {
        Emscripten_SetCanvasSize(wdata, wdata->non_fill_document_width, wdata->non_fill_document_height);
    } else {
        wdata->owns_canvas = true;
        Emscripten_SetWindowFillDocument(_this, window, fill_document);
        SDL_SetMouseFocus(window);
        SDL_SetKeyboardFocus(window);
    }

    Emscripten_RegisterEventHandlers(wdata);

    // Make the emscripten "fullscreen" button go through SDL.
    MAIN_THREAD_EM_ASM({
        Module['requestFullscreen'] = function(lockPointer, resizeCanvas) {
            _requestFullscreenThroughSDL($0);
        };
    }, window);

    // Ensure various things are added to the window's properties
    SDL_SetStringProperty(window->props, SDL_PROP_WINDOW_EMSCRIPTEN_CANVAS_ID_STRING, wdata->canvas_id);
    SDL_SetStringProperty(window->props, SDL_PROP_WINDOW_EMSCRIPTEN_KEYBOARD_ELEMENT_STRING, wdata->keyboard_element);

    // Window has been successfully created
    return true;
}

static void Emscripten_SetWindowResizable(SDL_VideoDevice *_this, SDL_Window * window, bool resizable)
{
    // this function just has to exist or the higher level won't let the window change its SDL_WINDOW_RESIZABLE flag.
}

void Emscripten_ActivateCanvas(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowData *data = window->internal;
    if (!data->owns_canvas) {
        SDL_WindowData *peer = Emscripten_FindCanvasPeer(_this, window);
        if (peer) {
            if (Emscripten_fill_document_window == peer->window) {
                Emscripten_SetWindowFillDocument(_this, peer->window, false);
            }
            peer->owns_canvas = false;
        }
        data->owns_canvas = true;
    }
    if ((window->flags & SDL_WINDOW_FILL_DOCUMENT) && window != Emscripten_fill_document_window) {
        if (!Emscripten_SetWindowFillDocument(_this, window, true)) {
            window->flags &= ~SDL_WINDOW_FILL_DOCUMENT;
        }
    }

    // The page can enter or leave fullscreen while this window is
    // hidden or a different window owns the canvas.
    if (!(window->flags & SDL_WINDOW_FULLSCREEN)) {
        data->fullscreen_on_parent = (window->flags & SDL_WINDOW_RESIZABLE) && Emscripten_GetCanvasFullscreenState(data) == 1;
    }
    Emscripten_UpdateCanvasSize(data, NULL);
}

static void Emscripten_ShowWindow(SDL_VideoDevice *_this, SDL_Window *window)
{
    window->internal->hidden_by_document = false;
    if (!window->internal->owns_canvas) {
        SDL_WindowData *peer = Emscripten_FindCanvasPeer(_this, window);
        if (peer && (peer->window->flags & SDL_WINDOW_FULLSCREEN) && !(peer->window->flags & SDL_WINDOW_HIDDEN)) {
            return;  // Don't resize a fullscreen canvas when showing a windowed peer.
        }
    }
    Emscripten_ActivateCanvas(_this, window);
    SDL_SetMouseFocus(window);
    SDL_SetKeyboardFocus(window);
}

static void Emscripten_HideWindow(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowID next = 0;
    if (window->internal && window->internal->owns_canvas) {
        // A visible peer won't get another show event when the owner goes away.
        SDL_WindowData *peer = Emscripten_FindCanvasPeer(_this, window);
        if (peer && !peer->window->is_destroying && !(peer->window->flags & SDL_WINDOW_HIDDEN)) {
            next = peer->window->id;
            Emscripten_ActivateCanvas(_this, peer->window);
        }
    }
    // A resize or focus event can close the peer.
    if (SDL_GetMouseFocus() == window) {
        SDL_SetMouseFocus(next ? SDL_GetWindowFromID(next) : NULL);
    }
    if (SDL_GetKeyboardFocus() == window) {
        SDL_SetKeyboardFocus(next ? SDL_GetWindowFromID(next) : NULL);
    }
}

static void Emscripten_SetWindowSize(SDL_VideoDevice *_this, SDL_Window *window)
{
    if (window->internal) {
        SDL_WindowData *data = window->internal;
        if (window == Emscripten_fill_document_window) {
            return;  // canvas size is being dictated by the browser window size, refuse request.
        }

        // update pixel ratio
        if (window->flags & SDL_WINDOW_HIGH_PIXEL_DENSITY) {
            data->pixel_ratio = emscripten_get_device_pixel_ratio();
        }
        data->requested_width = window->pending.w;
        data->requested_height = window->pending.h;
        data->non_fill_document_width = data->requested_width;
        data->non_fill_document_height = data->requested_height;
        Emscripten_SetCanvasSize(data, window->pending.w, window->pending.h);
        SDL_SendWindowEvent(window, SDL_EVENT_WINDOW_RESIZED, window->pending.w, window->pending.h);
    }
}

static void Emscripten_GetWindowSizeInPixels(SDL_VideoDevice *_this, SDL_Window *window, int *w, int *h)
{
    SDL_WindowData *data = window->internal;
    if (!data) {
        *w = window->w;
        *h = window->h;
        return;
    }

    bool read_canvas = data->owns_canvas && !(window->flags & SDL_WINDOW_HIDDEN);
#ifdef __EMSCRIPTEN_PTHREADS__
    // Sample before reading so a concurrent change invalidates the cache.
    const int generation = SDL_GetAtomicInt(&canvas_size_generation);
    if (data->watching_size && data->size_generation == generation) {
        read_canvas = false;
    }
#endif
    int width, height;
    if (read_canvas && emscripten_get_canvas_element_size(data->canvas_id, &width, &height) == EMSCRIPTEN_RESULT_SUCCESS) {
        data->pixel_w = width;
        data->pixel_h = height;
#ifdef __EMSCRIPTEN_PTHREADS__
        data->size_generation = generation;
#endif
    }
    *w = data->pixel_w;
    *h = data->pixel_h;
}

static void Emscripten_DestroyWindow(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowData *data;

    if (window == Emscripten_fill_document_window) {
        Emscripten_SetWindowFillDocument(_this, window, false);
    }

    if (window->internal) {
        data = window->internal;

#ifdef __EMSCRIPTEN_PTHREADS__
        if (data->watching_size) {
            MAIN_THREAD_EM_ASM({
                const observers = Module['SDL3'].sizeObservers;
                observers.get($0).disconnect();
                observers.delete($0);
            }, window->id);
        }
#endif
        Emscripten_UnregisterEventHandlers(data);

        SDL_WindowData *peer = Emscripten_FindCanvasPeer(_this, window);
        if (peer) {
            if (data->owns_canvas) {
                peer->owns_canvas = true;
            }
        } else {
            // Leave the canvas in the page and release its backing store.
            emscripten_set_canvas_element_size(data->canvas_id, 0, 0);
            MAIN_THREAD_EM_ASM({
                const canvas = document.querySelector(UTF8ToString($0));
                if (canvas) {
                    Module['SDL3'].withFinalLayout(canvas, () => Module['SDL3'].restoreCanvasStyles(canvas));
                }
            }, data->canvas_id);
        }
        SDL_free(data->canvas_id);

        SDL_free(data->keyboard_element);

        SDL_free(window->internal);
        window->internal = NULL;
    }

    MAIN_THREAD_EM_ASM({
        // just ignore clicks on the fullscreen button while there's no SDL window.
        Module['requestFullscreen'] = function(lockPointer, resizeCanvas) {};
    });
}

static SDL_FullscreenResult Emscripten_SetWindowFullscreen(SDL_VideoDevice *_this, SDL_Window *window, SDL_VideoDisplay *display, SDL_FullscreenOp fullscreen)
{
    SDL_WindowData *data;
    int res = -1;

    if (window->internal) {
        data = window->internal;

        if (data->fullscreen_change_in_progress) {
            if ((fullscreen == SDL_FULLSCREEN_OP_ENTER) || (fullscreen == SDL_FULLSCREEN_OP_LEAVE)) {
                data->queued_fullscreen_request = (int) fullscreen;  // LEAVE happens to be zero, ENTER happens to be 1.
            }
            return SDL_FULLSCREEN_PENDING;
        }

        // SDL applies the windowed state when it shows or destroys a helper.
        // Only the fullscreen window should exit the browser's fullscreen mode.
        if (fullscreen == SDL_FULLSCREEN_OP_LEAVE && display->fullscreen_window && display->fullscreen_window != window) {
            return SDL_FULLSCREEN_SUCCEEDED;
        }
        if (fullscreen == SDL_FULLSCREEN_OP_ENTER && !data->owns_canvas) {
            Emscripten_ActivateCanvas(_this, window);
        }
        EmscriptenFullscreenChangeEvent fsevent;
        if (emscripten_get_fullscreen_status(&fsevent) == EMSCRIPTEN_RESULT_SUCCESS) {
            if ((fullscreen != SDL_FULLSCREEN_OP_LEAVE) == fsevent.isFullscreen) {
                // There won't be a fullscreenchange event. Read the actual
                // layout once SDL has applied its fullscreen state.
                data->fullscreen_on_parent = fsevent.isFullscreen && Emscripten_GetCanvasFullscreenState(data) == 1;
                data->fullscreen_size_pending = fsevent.isFullscreen;
                return SDL_FULLSCREEN_SUCCEEDED;
            }
        }

        if (fullscreen) {
            // This driver exposes only the desktop mode. Size the backing
            // store on fullscreenchange instead of asking the SDK to restore
            // old CSS and pixels over a window that may have been replaced.
            res = emscripten_request_fullscreen(data->canvas_id, 1);
        } else {
            res = emscripten_exit_fullscreen();
        }
    }

    if (res == EMSCRIPTEN_RESULT_SUCCESS || res == EMSCRIPTEN_RESULT_DEFERRED) {
        // Claim the display on a successful enter so a new window can't
        // cancel it. Keep the owner until fullscreenchange on exit, even
        // when the canvas has no ID to identify it in the event.
        data->fullscreen_change_in_progress = (fullscreen == SDL_FULLSCREEN_OP_LEAVE) ? FULLSCREEN_LEAVING : FULLSCREEN_ENTERING;
        return (res == EMSCRIPTEN_RESULT_SUCCESS && fullscreen != SDL_FULLSCREEN_OP_LEAVE) ? SDL_FULLSCREEN_SUCCEEDED : SDL_FULLSCREEN_PENDING;
    }
    return SDL_FULLSCREEN_FAILED;
}

static void Emscripten_SetWindowTitle(SDL_VideoDevice *_this, SDL_Window *window)
{
    emscripten_set_window_title(window->title);
}

static void remove_icons()
{
    // Remove the favicons we set, if any
    MAIN_THREAD_EM_ASM({
        var links = document.querySelectorAll("link[rel~='icon']");
        links.forEach((link) => {
            if (!link) {
                return;
            }

            if (link.href && link.href.startsWith('blob:')) {
                URL.revokeObjectURL(link.href);
            }

            link.parentNode.removeChild(link);
        });
    });
}

static bool Emscripten_SetWindowIcon(SDL_VideoDevice *_this, SDL_Window *window, SDL_Surface *icon)
{
    if (!icon) {
        remove_icons();
        return true;
    }

    SDL_Surface **images = SDL_GetSurfaceImages(icon, NULL);
    if (!images) {
        return false;
    }

    remove_icons();

    for (int i = 0; images[i]; ++i) {
        if (!images[i]) {
            continue;
        }

        SDL_IOStream *stream = SDL_IOFromDynamicMem();
        if (!stream) {
            continue;
        }

        // Encode icon to PNG using SDL's native PNG encoder
        if (!SDL_SavePNG_IO(images[i], stream, false)) {
            SDL_CloseIO(stream);
            continue;
        }

        // Get the PNG data from the stream
        void *png_data = SDL_GetPointerProperty(
            SDL_GetIOProperties(stream),
            SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER,
            NULL
        );
        size_t png_size = (size_t)SDL_GetIOSize(stream);

        // Pass PNG data to JavaScript
        MAIN_THREAD_EM_ASM({
            // Use `.slice` to make a copy of the data if we are dealing with a SharedArrayBuffer, or `.subarray` to create a
            // view into the existing buffer if its non-shared.
            var ptr = Number($0);
            var len = Number($1);
            var pngData = HEAPU8.buffer instanceof ArrayBuffer ? HEAPU8.subarray(ptr, ptr + len) : HEAPU8.slice(ptr, ptr + len);

            var blob = new Blob([pngData], {type: 'image/png'});
            var url = URL.createObjectURL(blob);

            // Add favicon
            link = document.createElement('link');
            link.rel = 'icon';
            link.href = url;
            link.type = 'image/png';
            link.sizes = Number($2) + 'x' + Number($3);
            document.head.appendChild(link);
        }, png_data, png_size, images[i]->w, images[i]->h);

        SDL_CloseIO(stream);
    }

    return true;
}

#endif // SDL_VIDEO_DRIVER_EMSCRIPTEN
