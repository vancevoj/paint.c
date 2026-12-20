# PcSdlPatch.cmake - fixes applied to the pinned SDL 3.4.18 source
# (FetchContent PATCH_COMMAND, run with cmake -P in the SDL source folder).
# Plain string replacements, so no patch tool is needed on any platform; a
# missing anchor stops the configure instead of building an unpatched SDL.
#
# 1. Wayland drag and drop (issue #4): when the source offers both
#    text/uri-list and text/plain (most file managers), SDL 3.4.18 took the
#    text type and then parsed that text as file URIs, so dropped files were
#    lost. Upstream SDL (main) checks for files first; same change here.
# 2. Portal file dialogs report the filter the user picked (issue #2 on
#    Linux): SDL 3.4.18 always reports -1 (a TODO in SDL_portaldialog.c), so
#    Save As could not tell that another type was chosen. The Response
#    signal's "current_filter" is matched to the filter names by name.

function(pc_sdl_patch file marker)
  file(READ "${file}" _s)
  string(FIND "${_s}" "${marker}" _done)
  if(NOT _done EQUAL -1)
    return()                                   # already patched
  endif()
  math(EXPR _last "${ARGC} - 1")
  foreach(_i RANGE 2 ${_last} 2)
    math(EXPR _j "${_i} + 1")
    set(_old "${ARGV${_i}}")
    set(_new "${ARGV${_j}}")
    string(FIND "${_s}" "${_old}" _at)
    if(_at EQUAL -1)
      message(FATAL_ERROR "PcSdlPatch: anchor not found in ${file}:\n${_old}")
    endif()
    string(REPLACE "${_old}" "${_new}" _s "${_s}")
  endforeach()
  file(WRITE "${file}" "${_s}")
endfunction()

# ---- 1. Wayland drag and drop ----------------------------------------------------
pc_sdl_patch(src/video/wayland/SDL_waylandevents.c "paintc: files first"
"            if (Wayland_data_offer_has_mime(data_device->drag_offer, text_mime_types[i])) {
                data_device->has_mime_text = true;
                data_device->mime_type = text_mime_types[i];
                wl_data_offer_accept(id, serial, text_mime_types[i]);
                break;
            }"
"            if (!data_device->has_mime_file && /* paintc: files first */
                Wayland_data_offer_has_mime(data_device->drag_offer, text_mime_types[i])) {
                data_device->has_mime_text = true;
                data_device->mime_type = text_mime_types[i];
                wl_data_offer_accept(id, serial, text_mime_types[i]);
                break;
            }")

# ---- 2. portal dialogs report the chosen filter ----------------------------------------
pc_sdl_patch(src/dialog/unix/SDL_portaldialog.c "paintc: current_filter"
# the callback data keeps the filter names
"    SDL_DialogFileCallback callback;
    void *userdata;
    const char *path;
} SignalCallback;"
"    SDL_DialogFileCallback callback;
    void *userdata;
    const char *path;
    char **filter_names; /* paintc: current_filter */
    int nfilters;
} SignalCallback;"
# read current_filter from the response
"        dbus->message_iter_recurse(&signal_iter, &result_array);
"
"        dbus->message_iter_recurse(&signal_iter, &result_array);

        int pc_filter = -1;
        {
            DBusMessageIter scan = result_array;
            while (dbus->message_iter_get_arg_type(&scan) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter ent, var, st;
                const char *key = NULL;
                dbus->message_iter_recurse(&scan, &ent);
                if (dbus->message_iter_get_arg_type(&ent) == DBUS_TYPE_STRING) {
                    dbus->message_iter_get_basic(&ent, &key);
                    if (key && !SDL_strcmp(key, \"current_filter\") && dbus->message_iter_next(&ent) &&
                        dbus->message_iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT) {
                        dbus->message_iter_recurse(&ent, &var);
                        if (dbus->message_iter_get_arg_type(&var) == DBUS_TYPE_STRUCT) {
                            const char *name = NULL;
                            dbus->message_iter_recurse(&var, &st);
                            if (dbus->message_iter_get_arg_type(&st) == DBUS_TYPE_STRING) {
                                dbus->message_iter_get_basic(&st, &name);
                                for (int i = 0; name && i < signal_data->nfilters; i++) {
                                    if (signal_data->filter_names[i] && !SDL_strcmp(name, signal_data->filter_names[i])) {
                                        pc_filter = i;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!dbus->message_iter_next(&scan)) {
                    break;
                }
            }
        }
"
"        signal_data->callback(signal_data->userdata, path, -1); // TODO: Fetch the index of the filter that was used"
"        signal_data->callback(signal_data->userdata, path, pc_filter);"
# free the names with the callback data
"        SDL_free((void *)signal_data->path);
        SDL_free(signal_data);"
"        SDL_free((void *)signal_data->path);
        for (int i = 0; i < signal_data->nfilters; i++) {
            SDL_free(signal_data->filter_names[i]);
        }
        SDL_free(signal_data->filter_names);
        SDL_free(signal_data);"
# keep the names when the dialog opens
"    data->callback = callback;
    data->userdata = userdata;
    data->path = SDL_strdup(signal_id);"
"    data->callback = callback;
    data->userdata = userdata;
    data->filter_names = NULL;
    data->nfilters = 0;
    if (filters && nfilters > 0) {
        data->filter_names = (char **)SDL_calloc((size_t)nfilters, sizeof(char *));
        if (data->filter_names) {
            for (int i = 0; i < nfilters; i++) {
                data->filter_names[i] = SDL_strdup(filters[i].name ? filters[i].name : \"\");
            }
            data->nfilters = nfilters;
        }
    }
    data->path = SDL_strdup(signal_id);")
