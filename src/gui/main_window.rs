use chrono::Local;
use gettextrs::gettext;
use log::{debug, error, info, trace};
#[cfg(all(target_os = "linux", feature = "mpris"))]
use mpris_server::PlaybackStatus;
use serde_json::json;
use std::error::Error;
use std::ffi::{c_char, c_int, c_void, CString};
use std::path::PathBuf;
use std::ptr;
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::{Arc, Mutex};

use crate::core::http_task::http_task;
use crate::core::logging::Logging;
use crate::core::microphone_thread::microphone_thread;
use crate::core::preferences::{Preferences, PreferencesInterface};
use crate::core::processing_thread::processing_thread;
use crate::core::thread_messages::{GUIMessage::*, *};
use crate::gui::history_store::{FavoritesStore, RecognitionHistoryStore};
#[cfg(all(target_os = "linux", feature = "mpris"))]
use crate::plugins::mpris_player::{get_player, update_song};
use crate::utils::csv_song_history::SongHistoryRecord;
use crate::utils::filesystem_operations::{
    clear_cache, obtain_favorites_csv_path, obtain_recognition_history_csv_path,
};

const RECORDING_OFF: i32 = 0;
const RECORDING_MICROPHONE: i32 = 1;
const RECORDING_LOOPBACK: i32 = 2;

const BOOL_PREF_NOTIFICATIONS: i32 = 0;
const BOOL_PREF_MPRIS: i32 = 1;
const BOOL_PREF_SYSTRAY: i32 = 2;
const BOOL_PREF_NO_DUPLICATES: i32 = 3;

const U64_PREF_REQUEST_INTERVAL: i32 = 0;
const U64_PREF_BUFFER_SIZE: i32 = 1;

#[repr(C)]
struct QtCallbacks {
    userdata: *mut c_void,
    ready: Option<unsafe extern "C" fn(*mut c_void)>,
    recognize_file: Option<unsafe extern "C" fn(*mut c_void, *const c_char)>,
    recording_mode_changed: Option<unsafe extern "C" fn(*mut c_void, i32)>,
    device_selected: Option<unsafe extern "C" fn(*mut c_void, i32)>,
    refresh_devices: Option<unsafe extern "C" fn(*mut c_void)>,
    update_bool_preference: Option<unsafe extern "C" fn(*mut c_void, i32, i32)>,
    update_u64_preference: Option<unsafe extern "C" fn(*mut c_void, i32, u64)>,
    wipe_history: Option<unsafe extern "C" fn(*mut c_void)>,
    remove_history: Option<unsafe extern "C" fn(*mut c_void, i32)>,
    add_favorite: Option<unsafe extern "C" fn(*mut c_void, i32)>,
    remove_favorite: Option<unsafe extern "C" fn(*mut c_void, i32)>,
}

#[repr(C)]
struct QtOptions {
    initial_recording: i32,
    notifications_enabled: i32,
    systray_enabled: i32,
    mpris_available: i32,
    mpris_enabled: i32,
    no_duplicates_enabled: i32,
    request_interval_secs: u64,
    buffer_size_secs: u64,
    icon_path: *const c_char,
    history_csv_path: *const c_char,
    favorites_csv_path: *const c_char,
    version: *const c_char,
}

#[repr(C)]
struct QtDevice {
    display_name: *const c_char,
    inner_name: *const c_char,
    is_monitor: i32,
}

#[repr(C)]
struct QtRecord {
    song_name: *const c_char,
    album: *const c_char,
    track_key: *const c_char,
    release_year: *const c_char,
    genre: *const c_char,
    recognition_date: *const c_char,
}

extern "C" {
    fn songrec_qt_run(callbacks: QtCallbacks, options: QtOptions) -> c_int;
    fn songrec_qt_quit();
    fn songrec_qt_show_window();
    fn songrec_qt_set_busy(busy: i32);
    fn songrec_qt_set_devices(
        devices: *const QtDevice,
        count: usize,
        selected_index: i32,
        recording_mode: i32,
    );
    fn songrec_qt_set_recording_mode(recording_mode: i32);
    fn songrec_qt_set_volume(percent: f32);
    fn songrec_qt_set_network_status(reachable: i32);
    fn songrec_qt_set_rate_limited(rate_limited: i32);
    fn songrec_qt_set_result(
        song_name: *const c_char,
        album_name: *const c_char,
        cover_image: *const u8,
        cover_image_len: usize,
    );
    fn songrec_qt_set_history(records: *const QtRecord, count: usize);
    fn songrec_qt_set_favorites(records: *const QtRecord, count: usize);
    fn songrec_qt_set_debug_log(log_text: *const c_char);
    fn songrec_qt_alert(title: *const c_char, body: *const c_char);
    fn songrec_qt_notify(title: *const c_char, body: *const c_char);
}

pub fn gui_main(
    log_object: Logging,
    recording: bool,
    input_file: Option<String>,
    enable_mpris_cli: bool,
) -> Result<(), Box<dyn Error>> {
    let state = Arc::new(QtGuiState::new(
        log_object,
        recording,
        input_file,
        enable_mpris_cli,
    )?);

    let icon_path = cstring_from_path(find_icon_path());
    let history_csv_path = cstring_from_path(obtain_recognition_history_csv_path()?);
    let favorites_csv_path = cstring_from_path(obtain_favorites_csv_path()?);
    let version = safe_cstring(env!("CARGO_PKG_VERSION"));

    let preferences = state.old_preferences.clone();
    let userdata = Arc::into_raw(state.clone()) as *mut c_void;
    let callbacks = QtCallbacks {
        userdata,
        ready: Some(qt_ready),
        recognize_file: Some(qt_recognize_file),
        recording_mode_changed: Some(qt_recording_mode_changed),
        device_selected: Some(qt_device_selected),
        refresh_devices: Some(qt_refresh_devices),
        update_bool_preference: Some(qt_update_bool_preference),
        update_u64_preference: Some(qt_update_u64_preference),
        wipe_history: Some(qt_wipe_history),
        remove_history: Some(qt_remove_history),
        add_favorite: Some(qt_add_favorite),
        remove_favorite: Some(qt_remove_favorite),
    };

    let options = QtOptions {
        initial_recording: bool_as_i32(recording),
        notifications_enabled: bool_as_i32(preferences.enable_notifications.unwrap_or(true)),
        systray_enabled: bool_as_i32(preferences.enable_systray.unwrap_or(false)),
        mpris_available: bool_as_i32(
            cfg!(all(target_os = "linux", feature = "mpris")) && enable_mpris_cli,
        ),
        mpris_enabled: bool_as_i32(preferences.enable_mpris_v2.unwrap_or(true)),
        no_duplicates_enabled: bool_as_i32(preferences.no_duplicates.unwrap_or(false)),
        request_interval_secs: preferences.request_interval_secs_v3.unwrap_or(8),
        buffer_size_secs: preferences.buffer_size_secs.unwrap_or(12),
        icon_path: icon_path.as_ptr(),
        history_csv_path: history_csv_path.as_ptr(),
        favorites_csv_path: favorites_csv_path.as_ptr(),
        version: version.as_ptr(),
    };

    unsafe {
        songrec_qt_run(callbacks, options);
        drop(Arc::from_raw(userdata as *const QtGuiState));
    }

    Ok(())
}

struct QtGuiState {
    preferences_interface: Arc<Mutex<PreferencesInterface>>,
    old_preferences: Preferences,
    history: Mutex<RecognitionHistoryStore>,
    favorites: Mutex<FavoritesStore>,
    devices: Mutex<Vec<DeviceListItem>>,
    selected_device_index: Mutex<Option<usize>>,
    recording_mode: AtomicI32,
    initial_recording: bool,
    backend_started: AtomicBool,
    enable_mpris_cli: bool,
    input_file: Mutex<Option<String>>,
    buffered_log: Mutex<String>,

    gui_tx: async_channel::Sender<GUIMessage>,
    gui_rx: async_channel::Receiver<GUIMessage>,
    microphone_tx: async_channel::Sender<MicrophoneMessage>,
    microphone_rx: async_channel::Receiver<MicrophoneMessage>,
    processing_tx: async_channel::Sender<ProcessingMessage>,
    processing_rx: async_channel::Receiver<ProcessingMessage>,
    http_tx: async_channel::Sender<HTTPMessage>,
    http_rx: async_channel::Receiver<HTTPMessage>,
    last_result: Mutex<String>,
}

impl QtGuiState {
    fn new(
        log_object: Logging,
        recording: bool,
        input_file: Option<String>,
        enable_mpris_cli: bool,
    ) -> Result<Self, Box<dyn Error>> {
        let (gui_tx, gui_rx) = async_channel::unbounded();
        let (microphone_tx, microphone_rx) = async_channel::unbounded();
        let (processing_tx, processing_rx) = async_channel::unbounded();
        let (http_tx, http_rx) = async_channel::unbounded();

        log_object.connect_to_gui_logger(gui_tx.clone());

        let preferences_interface = PreferencesInterface::new();
        let old_preferences = preferences_interface.preferences.clone();

        Ok(QtGuiState {
            preferences_interface: Arc::new(Mutex::new(preferences_interface)),
            old_preferences,
            history: Mutex::new(RecognitionHistoryStore::new(
                obtain_recognition_history_csv_path,
            )?),
            favorites: Mutex::new(FavoritesStore::new(obtain_favorites_csv_path)?),
            devices: Mutex::new(Vec::new()),
            selected_device_index: Mutex::new(None),
            recording_mode: AtomicI32::new(if recording {
                RECORDING_MICROPHONE
            } else {
                RECORDING_OFF
            }),
            initial_recording: recording,
            backend_started: AtomicBool::new(false),
            enable_mpris_cli,
            input_file: Mutex::new(input_file),
            buffered_log: Mutex::new(String::new()),
            gui_tx,
            gui_rx,
            microphone_tx,
            microphone_rx,
            processing_tx,
            processing_rx,
            http_tx,
            http_rx,
            last_result: Mutex::new(String::new()),
        })
    }

    fn start_backend(self: &Arc<Self>) {
        if self.backend_started.swap(true, Ordering::SeqCst) {
            return;
        }

        clear_cache();
        self.send_history();
        self.send_favorites();

        let microphone_rx = self.microphone_rx.clone();
        let microphone_tx = self.microphone_tx.clone();
        let processing_tx = self.processing_tx.clone();
        let gui_tx = self.gui_tx.clone();
        let preferences_interface = self.preferences_interface.clone();
        spawn_big_thread(move || {
            microphone_thread(
                microphone_rx,
                microphone_tx,
                processing_tx,
                gui_tx,
                preferences_interface,
            );
        });

        let processing_rx = self.processing_rx.clone();
        let http_tx = self.http_tx.clone();
        let gui_tx = self.gui_tx.clone();
        spawn_big_thread(move || {
            processing_thread(processing_rx, http_tx, gui_tx);
        });

        let http_rx = self.http_rx.clone();
        let gui_tx = self.gui_tx.clone();
        let microphone_tx = self.microphone_tx.clone();
        spawn_glib_loop(move || http_task(http_rx, gui_tx, microphone_tx));

        let state = self.clone();
        spawn_glib_loop(move || state.gui_message_loop());

        if let Some(input_file) = self.input_file.lock().unwrap().take() {
            unsafe { songrec_qt_set_busy(1) };
            self.processing_tx
                .try_send(ProcessingMessage::ProcessAudioFile(input_file))
                .unwrap();
        }
    }

    async fn gui_message_loop(self: Arc<Self>) {
        #[cfg(all(target_os = "linux", feature = "mpris"))]
        let mut mpris_obj = {
            let player =
                if self.enable_mpris_cli && self.old_preferences.enable_mpris_v2 != Some(false) {
                    let player_maybe = get_player(true).await;
                    if let Some(ref player) = player_maybe {
                        player.connect_quit(move |_player| unsafe {
                            songrec_qt_quit();
                        });
                        player.connect_raise(move |_player| unsafe {
                            songrec_qt_show_window();
                        });
                    }
                    player_maybe
                } else {
                    None
                };
            if self.enable_mpris_cli
                && self.old_preferences.enable_mpris_v2 != Some(false)
                && player.is_none()
            {
                println!("{}", gettext("Unable to enable MPRIS support"))
            }
            player
        };
        #[cfg(all(target_os = "linux", feature = "mpris"))]
        let mut last_cover_path = None;

        while let Ok(gui_message) = self.gui_rx.recv().await {
            if let AppendToLog(log_string) = gui_message {
                self.append_log(log_string);
                continue;
            }

            if let MicrophoneVolumePercent(_) = gui_message {
                trace!("Received GUI message: {:?}", gui_message);
            } else if let SongRecognized(ref msg) = gui_message {
                debug!(
                    "Received GUI message: SongRecognized({})",
                    json!({
                        "artist_name": msg.artist_name,
                        "album_name": msg.album_name,
                        "song_name": msg.song_name,
                        "cover_image": msg.cover_image.as_ref().map(|data| format!("{:02x?}...", &data[..data.len().min(16)])),
                        "track_key": msg.track_key,
                        "release_year": msg.release_year,
                        "genre": msg.genre,
                        "shazam_json": msg.shazam_json,
                    })
                );
            } else {
                debug!("Received GUI message: {:?}", gui_message);
            }

            match gui_message {
                ErrorMessage(_) | NetworkStatus(_) | SongRecognized(_) => unsafe {
                    songrec_qt_set_busy(0);
                },
                _ => {}
            }

            match gui_message {
                UpdatePreference(new_preference) => {
                    self.preferences_interface
                        .lock()
                        .unwrap()
                        .update(new_preference);

                    #[cfg(all(target_os = "linux", feature = "mpris"))]
                    if self.enable_mpris_cli {
                        let mpris_enabled = self
                            .preferences_interface
                            .lock()
                            .unwrap()
                            .preferences
                            .enable_mpris_v2
                            != Some(false);

                        if mpris_enabled && mpris_obj.is_none() {
                            mpris_obj = {
                                let player_maybe = get_player(true).await;
                                if let Some(ref player) = player_maybe {
                                    player.connect_quit(move |_player| unsafe {
                                        songrec_qt_quit();
                                    });
                                    player.connect_raise(move |_player| unsafe {
                                        songrec_qt_show_window();
                                    });
                                } else {
                                    println!("{}", gettext("Unable to enable MPRIS support"))
                                }
                                player_maybe
                            };
                        } else if let Some(ref player) = mpris_obj {
                            if mpris_enabled != player.can_play() {
                                player.set_can_play(mpris_enabled).await.ok();
                            }
                        }
                    }
                }
                ErrorMessage(string) => {
                    let suppress_no_match = string == gettext("No match for this song")
                        && self.recording_mode.load(Ordering::SeqCst) != RECORDING_OFF;

                    if !suppress_no_match {
                        error!("Displaying error: {}", string);
                        qt_alert(&gettext("Application error"), &string);

                        if string != gettext("No match for this song") {
                            self.notify_if_enabled(&gettext("Application error"), &string);
                        }
                    }
                }
                RateLimitState(is_rate_limited) => {
                    unsafe { songrec_qt_set_rate_limited(bool_as_i32(is_rate_limited)) };
                    if is_rate_limited {
                        self.notify_if_enabled(
                            &gettext("Network error"),
                            &gettext("ERROR: Your IP has been rate-limited"),
                        );
                    }
                }
                NetworkStatus(network_is_reachable) => {
                    unsafe { songrec_qt_set_network_status(bool_as_i32(network_is_reachable)) };
                    if !network_is_reachable {
                        self.notify_if_enabled(
                            &gettext("Network error"),
                            &gettext("Shazam servers are not reachable, are you connected?"),
                        );
                    }

                    #[cfg(all(target_os = "linux", feature = "mpris"))]
                    {
                        let mpris_enabled = self
                            .preferences_interface
                            .lock()
                            .unwrap()
                            .preferences
                            .enable_mpris_v2
                            != Some(false);

                        if mpris_enabled {
                            let mpris_status = if network_is_reachable {
                                PlaybackStatus::Playing
                            } else {
                                PlaybackStatus::Paused
                            };

                            if let Some(ref player) = mpris_obj {
                                if let Err(error) = player.set_playback_status(mpris_status).await {
                                    error!("Could not set MPRIS playback status: {:?}", error);
                                }
                            }
                        }
                    }
                }
                SongRecognized(message) => {
                    self.handle_song_recognized(&message).await;

                    #[cfg(all(target_os = "linux", feature = "mpris"))]
                    if self
                        .preferences_interface
                        .lock()
                        .unwrap()
                        .preferences
                        .enable_mpris_v2
                        != Some(false)
                    {
                        if let Some(ref player) = mpris_obj {
                            update_song(player, &message, &mut last_cover_path).await;
                        }
                    }
                }
                DevicesList(devices) => {
                    self.handle_devices_list(devices);
                }
                MicrophoneRecording => unsafe {
                    songrec_qt_set_volume(0.0);
                },
                MicrophoneVolumePercent(percent) => unsafe {
                    songrec_qt_set_volume(percent.clamp(0.0, 100.0));
                },
                AppendToLog(_) => unreachable!(),
            }
        }
    }

    async fn handle_song_recognized(&self, message: &SongRecognizedMessage) {
        let song_name = format!("{} - {}", message.artist_name, message.song_name);
        let album_name = message.album_name.clone().unwrap_or_default();

        unsafe {
            let c_song_name = safe_cstring(&song_name);
            let c_album_name = safe_cstring(&album_name);
            let (cover_ptr, cover_len) = message
                .cover_image
                .as_ref()
                .map(|cover| (cover.as_ptr(), cover.len()))
                .unwrap_or((ptr::null(), 0));
            songrec_qt_set_result(
                c_song_name.as_ptr(),
                c_album_name.as_ptr(),
                cover_ptr,
                cover_len,
            );
        }

        let mut last_result = self.last_result.lock().unwrap();
        if *last_result == song_name {
            return;
        }
        *last_result = song_name.clone();
        drop(last_result);

        self.notify_if_enabled(&gettext("Song recognized"), &song_name);

        let new_entry = SongHistoryRecord {
            song_name,
            album: Some(album_name),
            track_key: Some(message.track_key.clone()),
            release_year: Some(message.release_year.clone().unwrap_or_default()),
            genre: Some(message.genre.clone().unwrap_or_default()),
            recognition_date: Local::now().format("%c").to_string(),
        };

        let no_duplicates = self
            .preferences_interface
            .lock()
            .unwrap()
            .preferences
            .no_duplicates
            == Some(true);

        {
            let mut history = self.history.lock().unwrap();
            if no_duplicates {
                history.remove(new_entry.clone());
            }
            history.add_row_and_save(new_entry);
        }
        self.send_history();
    }

    fn handle_devices_list(&self, devices: Vec<DeviceListItem>) {
        let old_device_name = self.old_preferences.current_device_name.clone();
        let mut selected_index = 0usize;
        let mut found_match = false;

        for (index, device) in devices.iter().enumerate() {
            if old_device_name.as_deref() == Some(device.inner_name.as_str()) {
                selected_index = index;
                found_match = true;
                break;
            }
        }

        if !found_match {
            if let Some((index, _)) = devices
                .iter()
                .enumerate()
                .find(|(_, device)| device.is_monitor)
            {
                selected_index = index;
            }
        }

        *self.devices.lock().unwrap() = devices;
        *self.selected_device_index.lock().unwrap() = Some(selected_index);

        if self.initial_recording && self.recording_mode.load(Ordering::SeqCst) != RECORDING_OFF {
            self.reconcile_recording_mode_with_selected_device();
            self.restart_recording();
        }

        self.send_devices();
    }

    fn reconcile_recording_mode_with_selected_device(&self) {
        if let Some(device) = self.selected_device() {
            let current_mode = self.recording_mode.load(Ordering::SeqCst);
            if current_mode == RECORDING_MICROPHONE && device.is_monitor {
                self.recording_mode
                    .store(RECORDING_LOOPBACK, Ordering::SeqCst);
            } else if current_mode == RECORDING_LOOPBACK && !device.is_monitor {
                self.recording_mode
                    .store(RECORDING_MICROPHONE, Ordering::SeqCst);
            }
        }
    }

    fn selected_device(&self) -> Option<DeviceListItem> {
        let selected_index = *self.selected_device_index.lock().unwrap();
        selected_index.and_then(|index| self.devices.lock().unwrap().get(index).cloned())
    }

    fn restart_recording(&self) {
        let mode = self.recording_mode.load(Ordering::SeqCst);
        self.microphone_tx
            .try_send(MicrophoneMessage::MicrophoneRecordStop)
            .unwrap();
        if mode == RECORDING_OFF {
            unsafe { songrec_qt_set_recording_mode(RECORDING_OFF) };
            return;
        }

        if let Some(device) = self.selected_device() {
            self.microphone_tx
                .try_send(MicrophoneMessage::MicrophoneRecordStart(device.inner_name))
                .unwrap();
        }
    }

    fn change_recording_mode(&self, mode: i32) {
        self.recording_mode.store(mode, Ordering::SeqCst);
        self.select_device_for_mode(mode);
        self.reconcile_recording_mode_with_selected_device();
        self.restart_recording();
        self.send_devices();
    }

    fn select_device_for_mode(&self, mode: i32) {
        if mode == RECORDING_OFF {
            return;
        }

        let devices = self.devices.lock().unwrap();
        if devices.is_empty() {
            return;
        }

        let selected_index = *self.selected_device_index.lock().unwrap();
        let selected_device_matches = selected_index
            .and_then(|index| devices.get(index))
            .map(|device| match mode {
                RECORDING_MICROPHONE => !device.is_monitor,
                RECORDING_LOOPBACK => device.is_monitor,
                _ => true,
            })
            .unwrap_or(false);

        if selected_device_matches {
            return;
        }

        let desired_index = devices
            .iter()
            .enumerate()
            .find(|(_, device)| match mode {
                RECORDING_MICROPHONE => !device.is_monitor,
                RECORDING_LOOPBACK => device.is_monitor,
                _ => true,
            })
            .map(|(index, _)| index)
            .unwrap_or(0);
        *self.selected_device_index.lock().unwrap() = Some(desired_index);
    }

    fn select_device(&self, index: usize) {
        let devices = self.devices.lock().unwrap();
        if index >= devices.len() {
            return;
        }
        let device = devices[index].clone();
        drop(devices);

        *self.selected_device_index.lock().unwrap() = Some(index);

        let mut new_preference = Preferences::new();
        new_preference.current_device_name = Some(device.inner_name.clone());
        self.gui_tx
            .try_send(GUIMessage::UpdatePreference(new_preference))
            .unwrap();

        self.reconcile_recording_mode_with_selected_device();
        self.restart_recording();
        unsafe {
            songrec_qt_set_recording_mode(self.recording_mode.load(Ordering::SeqCst));
        }
    }

    fn update_bool_preference(&self, key: i32, value: bool) {
        let mut preference = Preferences::new();
        match key {
            BOOL_PREF_NOTIFICATIONS => preference.enable_notifications = Some(value),
            BOOL_PREF_MPRIS => preference.enable_mpris_v2 = Some(value),
            BOOL_PREF_SYSTRAY => preference.enable_systray = Some(value),
            BOOL_PREF_NO_DUPLICATES => preference.no_duplicates = Some(value),
            _ => return,
        }
        self.gui_tx
            .try_send(GUIMessage::UpdatePreference(preference))
            .unwrap();
    }

    fn update_u64_preference(&self, key: i32, value: u64) {
        let mut preference = Preferences::new();
        match key {
            U64_PREF_REQUEST_INTERVAL => preference.request_interval_secs_v3 = Some(value),
            U64_PREF_BUFFER_SIZE => preference.buffer_size_secs = Some(value),
            _ => return,
        }
        self.gui_tx
            .try_send(GUIMessage::UpdatePreference(preference))
            .unwrap();
    }

    fn add_favorite(&self, row: usize) {
        let record = self.history.lock().unwrap().records().get(row).cloned();
        if let Some(record) = record {
            self.favorites.lock().unwrap().add_row_and_save(record);
            self.send_favorites();
        }
    }

    fn remove_history(&self, row: usize) {
        self.history.lock().unwrap().remove_at(row);
        self.send_history();
    }

    fn remove_favorite(&self, row: usize) {
        self.favorites.lock().unwrap().remove_at(row);
        self.send_favorites();
    }

    fn wipe_history(&self) {
        self.history.lock().unwrap().wipe_and_save();
        self.send_history();
    }

    fn send_devices(&self) {
        let devices = self.devices.lock().unwrap();
        let selected_index = self.selected_device_index.lock().unwrap().unwrap_or(0);
        let display_names: Vec<CString> = devices
            .iter()
            .map(|device| safe_cstring(&device.display_name))
            .collect();
        let inner_names: Vec<CString> = devices
            .iter()
            .map(|device| safe_cstring(&device.inner_name))
            .collect();
        let qt_devices: Vec<QtDevice> = devices
            .iter()
            .enumerate()
            .map(|(index, device)| QtDevice {
                display_name: display_names[index].as_ptr(),
                inner_name: inner_names[index].as_ptr(),
                is_monitor: bool_as_i32(device.is_monitor),
            })
            .collect();

        unsafe {
            songrec_qt_set_devices(
                qt_devices.as_ptr(),
                qt_devices.len(),
                selected_index as i32,
                self.recording_mode.load(Ordering::SeqCst),
            );
        }
    }

    fn send_history(&self) {
        let history = self.history.lock().unwrap();
        send_records_to_qt(history.records(), true);
    }

    fn send_favorites(&self) {
        let favorites = self.favorites.lock().unwrap();
        send_records_to_qt(favorites.records(), false);
    }

    fn append_log(&self, log_string: String) {
        const MAX_LOG_SIZE: usize = 2 * 1024 * 1024;

        let mut buffer = self.buffered_log.lock().unwrap();
        buffer.push_str(&log_string);
        if buffer.len() > MAX_LOG_SIZE {
            let to_cut: String = buffer.chars().take(buffer.len() - MAX_LOG_SIZE).collect();
            buffer.drain(..to_cut.len());
        }
        let c_log = safe_cstring(&buffer);
        unsafe {
            songrec_qt_set_debug_log(c_log.as_ptr());
        }
    }

    fn notify_if_enabled(&self, title: &str, body: &str) {
        if self
            .preferences_interface
            .lock()
            .unwrap()
            .preferences
            .enable_notifications
            == Some(true)
        {
            qt_notify(title, body);
        }
    }
}

unsafe extern "C" fn qt_ready(userdata: *mut c_void) {
    arc_from_userdata(userdata).start_backend();
}

unsafe extern "C" fn qt_recognize_file(userdata: *mut c_void, path: *const c_char) {
    let path = c_char_to_string(path);
    if path.is_empty() {
        return;
    }
    info!("Picked file: {}", path);
    songrec_qt_set_busy(1);
    state_from_userdata(userdata)
        .processing_tx
        .try_send(ProcessingMessage::ProcessAudioFile(path))
        .unwrap();
}

unsafe extern "C" fn qt_recording_mode_changed(userdata: *mut c_void, mode: i32) {
    state_from_userdata(userdata).change_recording_mode(mode);
}

unsafe extern "C" fn qt_device_selected(userdata: *mut c_void, index: i32) {
    if index >= 0 {
        state_from_userdata(userdata).select_device(index as usize);
    }
}

unsafe extern "C" fn qt_refresh_devices(userdata: *mut c_void) {
    state_from_userdata(userdata)
        .microphone_tx
        .try_send(MicrophoneMessage::RefreshDevices)
        .unwrap();
}

unsafe extern "C" fn qt_update_bool_preference(userdata: *mut c_void, key: i32, value: i32) {
    state_from_userdata(userdata).update_bool_preference(key, value != 0);
}

unsafe extern "C" fn qt_update_u64_preference(userdata: *mut c_void, key: i32, value: u64) {
    state_from_userdata(userdata).update_u64_preference(key, value);
}

unsafe extern "C" fn qt_wipe_history(userdata: *mut c_void) {
    state_from_userdata(userdata).wipe_history();
}

unsafe extern "C" fn qt_remove_history(userdata: *mut c_void, row: i32) {
    if row >= 0 {
        state_from_userdata(userdata).remove_history(row as usize);
    }
}

unsafe extern "C" fn qt_add_favorite(userdata: *mut c_void, row: i32) {
    if row >= 0 {
        state_from_userdata(userdata).add_favorite(row as usize);
    }
}

unsafe extern "C" fn qt_remove_favorite(userdata: *mut c_void, row: i32) {
    if row >= 0 {
        state_from_userdata(userdata).remove_favorite(row as usize);
    }
}

fn spawn_glib_loop<F, Fut>(make_future: F)
where
    F: FnOnce() -> Fut + Send + 'static,
    Fut: std::future::Future<Output = ()> + 'static,
{
    spawn_big_thread(move || {
        let context = glib::MainContext::new();
        let main_loop = glib::MainLoop::new(Some(&context), false);
        context
            .with_thread_default(|| {
                let main_loop_inner = main_loop.clone();
                context.spawn_local(async move {
                    make_future().await;
                    main_loop_inner.quit();
                });
                main_loop.run();
            })
            .unwrap();
    });
}

fn send_records_to_qt(records: &[SongHistoryRecord], history: bool) {
    let c_records: Vec<[CString; 6]> = records
        .iter()
        .map(|record| {
            [
                safe_cstring(&record.song_name),
                safe_cstring(record.album.as_deref().unwrap_or_default()),
                safe_cstring(record.track_key.as_deref().unwrap_or_default()),
                safe_cstring(record.release_year.as_deref().unwrap_or_default()),
                safe_cstring(record.genre.as_deref().unwrap_or_default()),
                safe_cstring(&record.recognition_date),
            ]
        })
        .collect();

    let qt_records: Vec<QtRecord> = c_records
        .iter()
        .map(|record| QtRecord {
            song_name: record[0].as_ptr(),
            album: record[1].as_ptr(),
            track_key: record[2].as_ptr(),
            release_year: record[3].as_ptr(),
            genre: record[4].as_ptr(),
            recognition_date: record[5].as_ptr(),
        })
        .collect();

    unsafe {
        if history {
            songrec_qt_set_history(qt_records.as_ptr(), qt_records.len());
        } else {
            songrec_qt_set_favorites(qt_records.as_ptr(), qt_records.len());
        }
    }
}

fn qt_alert(title: &str, body: &str) {
    unsafe {
        let c_title = safe_cstring(title);
        let c_body = safe_cstring(body);
        songrec_qt_alert(c_title.as_ptr(), c_body.as_ptr());
    }
}

fn qt_notify(title: &str, body: &str) {
    unsafe {
        let c_title = safe_cstring(title);
        let c_body = safe_cstring(body);
        songrec_qt_notify(c_title.as_ptr(), c_body.as_ptr());
    }
}

unsafe fn state_from_userdata<'a>(userdata: *mut c_void) -> &'a QtGuiState {
    &*(userdata as *const QtGuiState)
}

unsafe fn arc_from_userdata(userdata: *mut c_void) -> Arc<QtGuiState> {
    let pointer = userdata as *const QtGuiState;
    Arc::increment_strong_count(pointer);
    Arc::from_raw(pointer)
}

unsafe fn c_char_to_string(value: *const c_char) -> String {
    if value.is_null() {
        return String::new();
    }
    std::ffi::CStr::from_ptr(value)
        .to_string_lossy()
        .into_owned()
}

fn safe_cstring(value: &str) -> CString {
    CString::new(value.replace('\0', "")).unwrap()
}

fn bool_as_i32(value: bool) -> i32 {
    if value {
        1
    } else {
        0
    }
}

fn cstring_from_path(path: PathBuf) -> CString {
    safe_cstring(&path.to_string_lossy())
}

fn find_icon_path() -> PathBuf {
    let candidates = [
        PathBuf::from("src/gui/custom_icon.png"),
        PathBuf::from("packaging/rootfs/usr/share/icons/hicolor/256x256/re.fossplant.songrec.png"),
        PathBuf::from("/usr/share/icons/hicolor/256x256/apps/re.fossplant.songrec.png"),
    ];

    candidates
        .iter()
        .cloned()
        .find(|path| path.exists())
        .unwrap_or_else(|| PathBuf::from("src/gui/custom_icon.png"))
}
