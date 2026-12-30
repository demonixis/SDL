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

#ifndef SDL_emscriptenvideo_h_
#define SDL_emscriptenvideo_h_

#include "../SDL_sysvideo.h"
#include "../../events/SDL_touch_c.h"
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

struct SDL_WindowData
{
    SDL_Window *window;
    SDL_Surface *surface;

    SDL_GLContext gl_context;

    int requested_width;
    int requested_height;
    double non_fill_document_width;
    double non_fill_document_height;

    char *canvas_id;
    char *keyboard_element;

    double pixel_ratio;
    int pixel_w, pixel_h;
#ifdef __EMSCRIPTEN_PTHREADS__
    int size_generation;
    bool watching_size;
#endif

    bool external_size;
    enum {
        CANVAS_SIZE_KNOWN,
        CANVAS_WAITING_FOR_LAYOUT,
        CANVAS_FULLSCREEN_CSS
    } size_state;
    bool owns_canvas;
    bool hidden_by_document;

    int queued_fullscreen_request; // -1=nothing pending, 0=want windowed, 1=want fullscreen
    enum {
        FULLSCREEN_IDLE,
        FULLSCREEN_ENTERING,
        FULLSCREEN_LEAVING
    } fullscreen_change_in_progress;
    bool fullscreen_on_parent;
    bool fullscreen_size_pending;

    bool has_pointer_lock;

    bool mouse_focus_loss_pending;
};

extern SDL_Window *Emscripten_fill_document_window;
extern void Emscripten_ActivateCanvas(SDL_VideoDevice *_this, SDL_Window *window);
extern bool Emscripten_GetCanvasCSSSize(SDL_WindowData *data, double *w, double *h);
extern bool Emscripten_DetectCanvasSize(SDL_WindowData *data, double *w, double *h);
extern void Emscripten_UpdateCanvasSize(SDL_WindowData *data, const EmscriptenUiEvent *uiEvent);
extern void Emscripten_SetCanvasSize(SDL_WindowData *data, double w, double h);

bool Emscripten_ShouldSetSwapInterval(int interval);
int Emscripten_GetPendingSwapInterval(void);

#endif // SDL_emscriptenvideo_h_
