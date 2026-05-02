#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {

struct SongRecQtCallbacks {
    void *userdata;
    void (*ready)(void *userdata);
    void (*recognize_file)(void *userdata, const char *path);
    void (*recording_mode_changed)(void *userdata, int32_t mode);
    void (*device_selected)(void *userdata, int32_t index);
    void (*refresh_devices)(void *userdata);
    void (*update_bool_preference)(void *userdata, int32_t key, int32_t value);
    void (*update_u64_preference)(void *userdata, int32_t key, uint64_t value);
    void (*wipe_history)(void *userdata);
    void (*remove_history)(void *userdata, int32_t row);
    void (*add_favorite)(void *userdata, int32_t row);
    void (*remove_favorite)(void *userdata, int32_t row);
};

struct SongRecQtOptions {
    int32_t initial_recording;
    int32_t notifications_enabled;
    int32_t systray_enabled;
    int32_t mpris_available;
    int32_t mpris_enabled;
    int32_t no_duplicates_enabled;
    uint64_t request_interval_secs;
    uint64_t buffer_size_secs;
    const char *icon_path;
    const char *history_csv_path;
    const char *favorites_csv_path;
    const char *version;
};

struct SongRecQtDevice {
    const char *display_name;
    const char *inner_name;
    int32_t is_monitor;
};

struct SongRecQtRecord {
    const char *song_name;
    const char *album;
    const char *track_key;
    const char *release_year;
    const char *genre;
    const char *recognition_date;
};

int32_t songrec_qt_run(SongRecQtCallbacks callbacks, SongRecQtOptions options);
void songrec_qt_quit();
void songrec_qt_show_window();
void songrec_qt_set_busy(int32_t busy);
void songrec_qt_set_devices(
    const SongRecQtDevice *devices,
    size_t count,
    int32_t selected_index,
    int32_t recording_mode
);
void songrec_qt_set_recording_mode(int32_t recording_mode);
void songrec_qt_set_volume(float percent);
void songrec_qt_set_network_status(int32_t reachable);
void songrec_qt_set_rate_limited(int32_t rate_limited);
void songrec_qt_set_result(
    const char *song_name,
    const char *album_name,
    const uint8_t *cover_image,
    size_t cover_image_len
);
void songrec_qt_set_history(const SongRecQtRecord *records, size_t count);
void songrec_qt_set_favorites(const SongRecQtRecord *records, size_t count);
void songrec_qt_set_debug_log(const char *log_text);
void songrec_qt_alert(const char *title, const char *body);
void songrec_qt_notify(const char *title, const char *body);

}
