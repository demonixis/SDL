#include "SDL_internal.h"
#include "../SDL_dialog.h"

#include <emscripten/emscripten.h>

EM_JS_DEPS(sdldialog, "$UTF8ToString,$lengthBytesUTF8,$stringToUTF8,$getValue,$setValue");

EMSCRIPTEN_KEEPALIVE void SDL_Emscripten_OnFileDialogComplete(SDL_DialogFileCallback callback, void *userdata, char **filelist, int filter)
{
    callback(userdata, (const char *const *)filelist, filter);

    // Asyncify can suspend the callback and return to JavaScript before it finishes.
    for (int i = 0; filelist[i]; ++i) {
        SDL_free(filelist[i]);
    }
    SDL_free(filelist);
}

EMSCRIPTEN_KEEPALIVE void SDL_Emscripten_OnFileDialogCancel(SDL_DialogFileCallback callback, void *userdata, int filter)
{
    const char *const filelist[] = { NULL };
    callback(userdata, filelist, filter);
}

EMSCRIPTEN_KEEPALIVE void SDL_Emscripten_OnFileDialogError(SDL_DialogFileCallback callback, void *userdata, int filter)
{
    SDL_SetError("Could not import files from the browser");
    callback(userdata, NULL, filter);
}

void SDL_SYS_ShowFileDialogWithProperties(SDL_FileDialogType type, SDL_DialogFileCallback callback, void *userdata, SDL_PropertiesID props)
{
    if (type == SDL_FILEDIALOG_OPENFOLDER || type == SDL_FILEDIALOG_SAVEFILE) {
        SDL_Unsupported();
        callback(userdata, NULL, -1);
        return;
    }

    SDL_DialogFileFilter *filters = SDL_GetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, NULL);
    int nfilters = (int)SDL_GetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 0);
    bool allow_many = SDL_GetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, false);

    /* *INDENT-OFF* */ // clang-format off
    MAIN_THREAD_EM_ASM({
        // File dialogs may be used before SDL_Init installs the pointer helpers.
        var SDL3 = Module['SDL3'] || (Module['SDL3'] = {});
        var pointerSize = $7;
        var toPtr = SDL3.JSVarToCPtr || (pointerSize == 8 ? BigInt : Number);
        var callback = toPtr($0);
        var userdata = toPtr($1);
        var c_filters = $2;
        var nfilters = $3;
        var allow_many = $4;
        var filterSize = $5;
        var patternOffset = $6;

        var filter = "";
        if (nfilters > 0 && c_filters !== 0) {
            for (var i = 0; i < nfilters; ++i) {
                var c_pattern = getValue(c_filters + i * filterSize + patternOffset, "*");
                var pattern = UTF8ToString(c_pattern);
                if (!pattern) {
                    continue;
                }

                if (pattern == "*") {
                    // Allow any file
                    filter = "";
                    break;
                }

                var extensions = pattern.split(';');
                for (var j = 0; j < extensions.length; ++j) {
                    if (filter != "") {
                        filter += ", ";
                    }
                    filter += "." + extensions[j];
                }
            }
        }

        var input = document.createElement("input");
        input.type = "file";
        input.multiple = !!allow_many;
        input.accept = filter;

        input.oncancel = function() {
            input.oncancel = null;
            input.onchange = null;
            _SDL_Emscripten_OnFileDialogCancel(callback, userdata, -1);
        };
        input.onchange = async function() {
            input.oncancel = null;
            input.onchange = null;

            var files = Array.from(input.files);
            if (files.length == 0) {
                _SDL_Emscripten_OnFileDialogCancel(callback, userdata, -1);
                return;
            }

            var filelist = _SDL_calloc(toPtr(files.length + 1), toPtr(pointerSize));
            if (!filelist) {
                _SDL_Emscripten_OnFileDialogError(callback, userdata, -1);
                return;
            }

            function stat(path) {
                try { return FS.lstat(path); } catch (e) { return null; }
            }

            function removePath(path, ino) {
                try {
                    var info = FS.lstat(path);
                    if (info.ino === ino) {
                        if (FS.isDir(info.mode)) {
                            FS.rmdir(path);
                        } else {
                            FS.unlink(path);
                        }
                    }
                } catch (e) {}
            }

            var paths = [];
            try {
                var buffers = await Promise.all(files.map(file => file.arrayBuffer()));
                var root = "/tmp/filedialog";
                var info = stat(root);
                if (!info) {
                    FS.mkdir(root);
                } else if (!FS.isDir(info.mode)) {
                    throw new Error("Invalid file dialog directory");
                }
                SDL3.dialog_count = SDL3.dialog_count || 0;
                for (var i = 0; i < files.length; ++i) {
                    var dir;
                    do {
                        dir = root + "/" + SDL3.dialog_count++;
                    } while (stat(dir));
                    var name = files[i].name;
                    if (!name || name == "." || name == ".." || name.includes("/") || name.includes("\0")) {
                        throw new Error("Invalid file name");
                    }
                    var entry = ({ dir: dir, path: dir + "/" + name });
                    FS.mkdir(dir);
                    entry.dirIno = FS.lstat(dir).ino;
                    paths.push(entry);
                    var stream = FS.open(entry.path, "w");
                    try {
                        entry.fileIno = FS.lstat(entry.path).ino;
                        var bytes = new Uint8Array(buffers[i]);
                        if (FS.write(stream, bytes, 0, bytes.length, 0) !== bytes.length) {
                            throw new Error("Incomplete file write");
                        }
                    } finally {
                        FS.close(stream);
                    }
                    var size = lengthBytesUTF8(entry.path) + 1;
                    entry.ptr = _SDL_malloc(toPtr(size));
                    if (!entry.ptr) {
                        throw new Error("Out of memory");
                    }
                    // JS heap helpers take numbers, even when C exports use BigInt.
                    stringToUTF8(entry.path, Number(entry.ptr), size);
                    setValue(Number(filelist) + i * pointerSize, Number(entry.ptr), "*");
                }
            } catch (e) {
                // Only remove files we created for this failed selection.
                for (var entry of paths) {
                    removePath(entry.path, entry.fileIno);
                    removePath(entry.dir, entry.dirIno);
                    if (entry.ptr) {
                        _SDL_free(entry.ptr);
                    }
                }
                _SDL_free(filelist);
                _SDL_Emscripten_OnFileDialogError(callback, userdata, -1);
                return;
            }

            // Keep application callbacks out of the import error handler.
            _SDL_Emscripten_OnFileDialogComplete(callback, userdata, filelist, -1);
        };

        input.click();
    }, callback, userdata, filters, nfilters, (int)allow_many,
       (int)sizeof(*filters), (int)offsetof(SDL_DialogFileFilter, pattern), (int)sizeof(char *));
    /* *INDENT-ON* */ // clang-format on
}
