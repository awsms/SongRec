#include "qt_bridge.h"

#include <QtCore/QByteArray>
#include <QtCore/QLoggingCategory>
#include <QtCore/QMetaObject>
#include <QtCore/QPoint>
#include <QtCore/QPointer>
#include <QtCore/QSignalBlocker>
#include <QtCore/QStringList>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtCore/QVariant>
#include <QtGui/QAccessible>
#include <QtGui/QCloseEvent>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QIcon>
#include <QtGui/QKeySequence>
#include <QtGui/QPixmap>
#include <QtGui/QAction>
#include <QtWidgets/QAccessibleWidget>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMainWindow>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QSystemTrayIcon>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QTableWidget>
#include <QtWidgets/QTableWidgetItem>
#include <QtWidgets/QTextEdit>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QToolBar>
#include <QtWidgets/QVBoxLayout>
#include <libintl.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace {

constexpr int RecordingOff = 0;
constexpr int RecordingMicrophone = 1;
constexpr int RecordingLoopback = 2;

constexpr int BoolPreferenceNotifications = 0;
constexpr int BoolPreferenceMpris = 1;
constexpr int BoolPreferenceSystray = 2;
constexpr int BoolPreferenceNoDuplicates = 3;

constexpr int U64PreferenceRequestInterval = 0;
constexpr int U64PreferenceBufferSize = 1;

QString gt(const char *text) {
    return QString::fromUtf8(gettext(text));
}

QString from_cstr(const char *text) {
    return QString::fromUtf8(text ? text : "");
}

struct DeviceRecord {
    QString display_name;
    QString inner_name;
    bool is_monitor = false;
};

struct TableRecord {
    QString song_name;
    QString album;
    QString track_key;
    QString release_year;
    QString genre;
    QString recognition_date;
};

QString artist_part(const QString &song_name) {
    const int separator = song_name.indexOf(QStringLiteral(" - "));
    if (separator >= 0) {
        return song_name.left(separator);
    }
    return song_name;
}

QString track_part(const QString &song_name) {
    const int separator = song_name.indexOf(QStringLiteral(" - "));
    if (separator >= 0) {
        return song_name.mid(separator + 3);
    }
    return song_name;
}

void copy_text(const QString &text) {
    if (QGuiApplication::clipboard()) {
        QGuiApplication::clipboard()->setText(text);
    }
}

QString label_text(QString text) {
    text.remove(QChar::fromLatin1('&'));
    if (text.endsWith(QChar::fromLatin1(':'))) {
        text.chop(1);
    }
    return text.trimmed();
}

void describe_widget(QWidget *widget, const char *object_name, const QString &accessible_name, const QString &accessible_description = QString()) {
    widget->setObjectName(QString::fromLatin1(object_name));
    widget->setAccessibleName(accessible_name);
    if (!accessible_description.isEmpty()) {
        widget->setAccessibleDescription(accessible_description);
    }
}

void describe_action(QAction *action, const QString &description) {
    action->setToolTip(description);
    action->setStatusTip(description);
}

void bind_label(QLabel *label, QWidget *buddy) {
    label->setBuddy(buddy);
    if (buddy->accessibleName().isEmpty()) {
        buddy->setAccessibleName(label_text(label->text()));
    }
}

void post_accessible_event(QObject *object, QAccessible::Event event_type) {
    if (!object || !QAccessible::isActive()) {
        return;
    }

    QAccessibleEvent event(object, event_type);
    QAccessible::updateAccessibility(&event);
}

void post_accessible_value(QWidget *widget, const QVariant &value) {
    if (!widget || !QAccessible::isActive()) {
        return;
    }

    QAccessibleValueChangeEvent event(widget, value);
    QAccessible::updateAccessibility(&event);
}

void post_accessible_table_change(QTableWidget *table) {
    if (!table || !QAccessible::isActive()) {
        return;
    }

    QAccessibleTableModelChangeEvent event(table, QAccessibleTableModelChangeEvent::ModelReset);
    QAccessible::updateAccessibility(&event);
}

void set_visible_accessible(QWidget *widget, bool visible) {
    const bool was_visible = widget->isVisible();
    widget->setVisible(visible);
    if (was_visible != widget->isVisible()) {
        post_accessible_event(widget, visible ? QAccessible::ObjectShow : QAccessible::ObjectHide);
    }
}

QTableWidgetItem *make_table_item(const QString &header, const QString &text, const QString &description = QString()) {
    auto *item = new QTableWidgetItem(text);
    item->setData(Qt::AccessibleTextRole, QStringLiteral("%1: %2").arg(header, text));
    if (!description.isEmpty()) {
        item->setData(Qt::AccessibleDescriptionRole, description);
    }
    item->setToolTip(text);
    return item;
}

QString record_description(const TableRecord &record) {
    QStringList details;
    if (!record.track_key.isEmpty()) {
        details << QStringLiteral("%1: %2").arg(gt("Track key"), record.track_key);
    }
    if (!record.release_year.isEmpty()) {
        details << QStringLiteral("%1: %2").arg(gt("Release year"), record.release_year);
    }
    if (!record.genre.isEmpty()) {
        details << QStringLiteral("%1: %2").arg(gt("Genre"), record.genre);
    }
    return details.join(QStringLiteral(". "));
}

class SummaryTableEventCellAccessible : public QAccessibleInterface {
public:
    explicit SummaryTableEventCellAccessible(QTableWidget *table)
        : table_(table) {}

    bool isValid() const override {
        return !table_.isNull();
    }

    QObject *object() const override {
        return table_;
    }

    QWindow *window() const override {
        if (!table_) {
            return nullptr;
        }
        QWidget *top_level = table_->window();
        return top_level ? top_level->windowHandle() : nullptr;
    }

    QAccessibleInterface *childAt(int x, int y) const override {
        Q_UNUSED(x);
        Q_UNUSED(y);
        return nullptr;
    }

    QAccessibleInterface *parent() const override {
        if (!table_) {
            return nullptr;
        }
        return QAccessible::queryAccessibleInterface(table_);
    }

    QAccessibleInterface *child(int index) const override {
        Q_UNUSED(index);
        return nullptr;
    }

    int childCount() const override {
        return 0;
    }

    int indexOfChild(const QAccessibleInterface *child) const override {
        Q_UNUSED(child);
        return -1;
    }

    QString text(QAccessible::Text text_type) const override {
        if (!table_) {
            return QString();
        }

        QTableWidgetItem *item = table_->currentItem();
        if (text_type == QAccessible::Name) {
            if (item) {
                const QString accessible_text = item->data(Qt::AccessibleTextRole).toString();
                return accessible_text.isEmpty() ? item->text() : accessible_text;
            }
            return table_->accessibleName();
        }
        if (text_type == QAccessible::Description) {
            if (item) {
                const QString accessible_description = item->data(Qt::AccessibleDescriptionRole).toString();
                if (!accessible_description.isEmpty()) {
                    return accessible_description;
                }
            }
            return table_->accessibleDescription();
        }
        return QString();
    }

    void setText(QAccessible::Text text_type, const QString &text) override {
        Q_UNUSED(text_type);
        Q_UNUSED(text);
    }

    QRect rect() const override {
        if (!table_) {
            return QRect();
        }

        QTableWidgetItem *item = table_->currentItem();
        if (item) {
            const QRect item_rect = table_->visualItemRect(item);
            if (item_rect.isValid()) {
                return QRect(table_->viewport()->mapToGlobal(item_rect.topLeft()), item_rect.size());
            }
        }
        return QRect(table_->mapToGlobal(QPoint(0, 0)), table_->size());
    }

    QAccessible::Role role() const override {
        return QAccessible::Cell;
    }

    QAccessible::State state() const override {
        QAccessible::State state;
        if (!table_ || !table_->isVisible()) {
            state.invisible = true;
            return state;
        }

        state.focusable = true;
        state.selectable = true;
        if (!table_->isEnabled()) {
            state.disabled = true;
        }
        if (table_->hasFocus()) {
            state.focused = true;
        }
        if (table_->currentItem() && table_->currentItem()->isSelected()) {
            state.selected = true;
        }
        return state;
    }

private:
    QPointer<QTableWidget> table_;
};

class SummaryTableAccessible : public QAccessibleWidget {
public:
    explicit SummaryTableAccessible(QWidget *widget)
        : QAccessibleWidget(widget, QAccessible::Table) {}

    int childCount() const override {
        return QAccessibleWidget::childCount();
    }

    QAccessibleInterface *child(int index) const override {
        if (index >= 0 && index < QAccessibleWidget::childCount()) {
            return QAccessibleWidget::child(index);
        }

        auto *table = qobject_cast<QTableWidget *>(widget());
        if (!table) {
            return nullptr;
        }
        return new SummaryTableEventCellAccessible(table);
    }

    QAccessibleInterface *childAt(int x, int y) const override {
        return QAccessibleWidget::childAt(x, y);
    }

    int indexOfChild(const QAccessibleInterface *child) const override {
        return QAccessibleWidget::indexOfChild(child);
    }

    QString text(QAccessible::Text text_type) const override {
        QWidget *table_widget = widget();
        if (!table_widget) {
            return QAccessibleWidget::text(text_type);
        }

        if (text_type == QAccessible::Name) {
            return table_widget->accessibleName();
        }
        if (text_type == QAccessible::Description) {
            return table_widget->accessibleDescription();
        }
        return QAccessibleWidget::text(text_type);
    }

    void *interface_cast(QAccessible::InterfaceType interface_type) override {
        if (interface_type == QAccessible::TableInterface
            || interface_type == QAccessible::TableCellInterface) {
            return nullptr;
        }
        return QAccessibleWidget::interface_cast(interface_type);
    }
};

QAccessibleInterface *songrec_accessible_factory(const QString &class_name, QObject *object) {
    Q_UNUSED(class_name);
    if (!object || !object->property("songrecAccessibleSummaryTable").toBool()) {
        return nullptr;
    }

    auto *widget = qobject_cast<QWidget *>(object);
    if (!widget) {
        return nullptr;
    }

    return new SummaryTableAccessible(widget);
}

void install_accessible_factory() {
    static bool installed = false;
    if (!installed) {
        QAccessible::installFactory(songrec_accessible_factory);
        installed = true;
    }
}

void suppress_known_qt_atspi_noise() {
    const QString existing_rules = QString::fromLocal8Bit(qgetenv("QT_LOGGING_RULES"));
    if (existing_rules.contains(QStringLiteral("qt.accessibility.atspi"))) {
        return;
    }

    QString rules = existing_rules;
    if (!rules.isEmpty() && !rules.endsWith(QChar::fromLatin1('\n'))) {
        rules.append(QChar::fromLatin1('\n'));
    }
    rules.append(QStringLiteral("qt.accessibility.atspi.warning=false"));
    QLoggingCategory::setFilterRules(rules);
}

class SongRecWindow : public QMainWindow {
public:
    SongRecWindow(SongRecQtCallbacks callbacks, SongRecQtOptions options)
        : callbacks_(callbacks),
          icon_path_(from_cstr(options.icon_path)),
          history_csv_path_(from_cstr(options.history_csv_path)),
          favorites_csv_path_(from_cstr(options.favorites_csv_path)),
          version_(from_cstr(options.version)),
          systray_enabled_(options.systray_enabled != 0) {
        setWindowTitle(QStringLiteral("SongRec"));
        describe_widget(this, "songrec-main-window", QStringLiteral("SongRec"), gt("Recognize songs from files, microphone input, or speaker output."));
        resize(977, 570);

        if (!icon_path_.isEmpty()) {
            const QIcon icon(icon_path_);
            setWindowIcon(icon);
            QGuiApplication::setWindowIcon(icon);
        }

        build_ui(options);
        build_tray();
        set_systray_enabled(systray_enabled_);
        set_recording_mode(options.initial_recording ? RecordingMicrophone : RecordingOff);
    }

    void emit_ready() {
        if (callbacks_.ready) {
            callbacks_.ready(callbacks_.userdata);
        }
    }

    void set_busy(bool busy) {
        recognize_file_button_->setEnabled(!busy);
        set_visible_accessible(busy_bar_, busy);
        if (busy) {
            post_accessible_event(busy_bar_, QAccessible::Alert);
        }
    }

    void set_devices(const std::vector<DeviceRecord> &devices, int selected_index, int recording_mode) {
        devices_ = devices;
        const bool has_monitor = std::any_of(devices_.begin(), devices_.end(), [](const DeviceRecord &device) {
            return device.is_monitor;
        });

        QSignalBlocker blocker(device_combo_);
        device_combo_->clear();
        for (const DeviceRecord &device : devices_) {
            device_combo_->addItem(device.display_name);
        }
        if (selected_index >= 0 && selected_index < device_combo_->count()) {
            device_combo_->setCurrentIndex(selected_index);
        }

        set_visible_accessible(loopback_check_, has_monitor);
        set_recording_mode(recording_mode);
    }

    void set_recording_mode(int mode) {
        recording_mode_ = mode;
        {
            QSignalBlocker microphone_blocker(microphone_check_);
            QSignalBlocker loopback_blocker(loopback_check_);
            microphone_check_->setChecked(mode == RecordingMicrophone);
            loopback_check_->setChecked(mode == RecordingLoopback);
        }

        const bool active = mode != RecordingOff;
        set_visible_accessible(audio_input_group_, active && device_combo_->count() > 0);
        set_visible_accessible(volume_label_, active);
        set_visible_accessible(volume_bar_, active);
        if (!active) {
            volume_bar_->setValue(0);
            post_accessible_value(volume_bar_, 0);
        }
    }

    void set_volume(float percent) {
        const int value = std::clamp(static_cast<int>(percent), 0, 100);
        if (volume_bar_->value() != value) {
            volume_bar_->setValue(value);
            post_accessible_value(volume_bar_, value);
        }
    }

    void set_network_status(bool reachable) {
        set_visible_accessible(no_network_label_, !reachable);
        if (!reachable) {
            post_accessible_event(no_network_label_, QAccessible::Alert);
        }
    }

    void set_rate_limited(bool rate_limited) {
        set_visible_accessible(rate_limited_label_, rate_limited);
        if (rate_limited) {
            post_accessible_event(rate_limited_label_, QAccessible::Alert);
        }
    }

    void set_result(const QString &song_name, const QString &album_name, const QByteArray &cover_image) {
        set_visible_accessible(results_group_, true);
        result_title_->setText(song_name);
        result_title_->setToolTip(album_name);
        result_title_->setAccessibleName(QStringLiteral("%1: %2").arg(gt("Recognized song"), song_name));
        result_title_->setAccessibleDescription(album_name.isEmpty() ? gt("No album information") : QStringLiteral("%1: %2").arg(gt("Album"), album_name));
        search_result_button_->setEnabled(!song_name.isEmpty());

        QPixmap pixmap;
        if (!cover_image.isEmpty() && pixmap.loadFromData(cover_image)) {
            result_cover_->setPixmap(pixmap.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            result_cover_->setAccessibleDescription(album_name.isEmpty() ? gt("Album cover") : QStringLiteral("%1: %2").arg(gt("Album cover"), album_name));
            set_visible_accessible(result_cover_, true);
        } else {
            result_cover_->clear();
            set_visible_accessible(result_cover_, false);
        }
        post_accessible_event(result_title_, QAccessible::NameChanged);
        post_accessible_event(results_group_, QAccessible::Alert);
    }

    void set_history(const std::vector<TableRecord> &records) {
        history_records_ = records;
        fill_table(history_table_, history_records_);
    }

    void set_favorites(const std::vector<TableRecord> &records) {
        favorite_records_ = records;
        fill_table(favorites_table_, favorite_records_);
    }

    void set_debug_log(const QString &log_text) {
        debug_log_ = log_text;
    }

    void alert(const QString &title, const QString &body) {
        QMessageBox::warning(this, title, body);
    }

    void notify(const QString &title, const QString &body) {
        if (tray_icon_ && tray_icon_->isVisible()) {
            tray_icon_->showMessage(title, body, QSystemTrayIcon::Information, 8000);
        }
    }

protected:
    void closeEvent(QCloseEvent *event) override {
        if (systray_enabled_ && tray_icon_ && QSystemTrayIcon::isSystemTrayAvailable()) {
            hide();
            event->ignore();
            return;
        }
        QMainWindow::closeEvent(event);
    }

private:
    void build_ui(const SongRecQtOptions &options) {
        auto *main_tabs = new QTabWidget(this);
        describe_widget(main_tabs, "main-tabs", gt("Main sections"));
        main_tabs->addTab(build_recognition_page(), gt("Recognize"));
        main_tabs->addTab(build_favorites_page(), gt("Favorites"));
        main_tabs->addTab(build_settings_page(options), gt("Settings"));
        setCentralWidget(main_tabs);

        auto *toolbar = addToolBar(gt("Main"));
        toolbar->setMovable(false);
        describe_widget(toolbar, "main-toolbar", gt("Main toolbar"));

        auto *open_action = toolbar->addAction(gt("Recognize from file"));
        describe_action(open_action, gt("Open an audio file and recognize the song"));
        open_action->setShortcut(QKeySequence::Open);
        connect(open_action, &QAction::triggered, this, [this]() { pick_file(); });

        auto *preferences_action = toolbar->addAction(gt("Preferences..."));
        describe_action(preferences_action, gt("Open the settings section"));
        preferences_action->setShortcut(QKeySequence::Preferences);
        connect(preferences_action, &QAction::triggered, this, [main_tabs]() { main_tabs->setCurrentIndex(2); });

        auto *menu_button = new QToolButton(this);
        menu_button->setText(QStringLiteral("..."));
        menu_button->setToolTip(gt("More actions"));
        describe_widget(menu_button, "more-actions-button", gt("More actions"), gt("Open the application menu"));
        menu_button->setPopupMode(QToolButton::InstantPopup);
        auto *menu = new QMenu(menu_button);
        menu->setAccessibleName(gt("Application menu"));
        menu->addAction(gt("Export to CSV"), this, [this]() { open_local_file(history_csv_path_); });
        menu->addAction(gt("About..."), this, [this]() { show_about_dialog(); });
        menu_button->setMenu(menu);
        toolbar->addWidget(menu_button);

        auto *quit_action = new QAction(this);
        quit_action->setShortcut(QKeySequence::Quit);
        addAction(quit_action);
        connect(quit_action, &QAction::triggered, qApp, &QApplication::quit);
    }

    QWidget *build_recognition_page() {
        auto *page = new QWidget(this);
        page->setObjectName(QStringLiteral("recognition-page"));
        auto *layout = new QHBoxLayout(page);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(14);

        auto *left_column = new QWidget(page);
        auto *left_layout = new QVBoxLayout(left_column);
        left_layout->setContentsMargins(0, 0, 0, 0);
        left_layout->setSpacing(14);

        auto *recognize_group = new QGroupBox(gt("Recognize songs"), left_column);
        describe_widget(recognize_group, "recognize-group", gt("Recognize songs"), gt("Controls for recognizing music from files, microphones, and speaker output."));
        auto *recognize_layout = new QGridLayout(recognize_group);
        recognize_file_button_ = new QPushButton(gt("Pick a file..."), recognize_group);
        describe_widget(recognize_file_button_, "recognize-file-button", gt("Pick an audio file"), gt("Open a file picker and recognize the selected audio file."));
        connect(recognize_file_button_, &QPushButton::clicked, this, [this]() { pick_file(); });
        busy_bar_ = new QProgressBar(recognize_group);
        busy_bar_->setRange(0, 0);
        busy_bar_->setTextVisible(true);
        describe_widget(busy_bar_, "recognize-file-progress", gt("Recognition in progress"), gt("SongRec is recognizing the selected audio file."));
        busy_bar_->setVisible(false);
        microphone_check_ = new QCheckBox(gt("Recognize from microphone"), recognize_group);
        loopback_check_ = new QCheckBox(gt("Recognize from my speakers"), recognize_group);
        describe_widget(microphone_check_, "microphone-recording-checkbox", gt("Recognize from microphone"), gt("Start or stop continuous recognition using microphone input."));
        describe_widget(loopback_check_, "loopback-recording-checkbox", gt("Recognize from my speakers"), gt("Start or stop continuous recognition using speaker output when a monitor device is available."));
        no_network_label_ = new QLabel(gt("Shazam servers are not reachable, are you connected?"), recognize_group);
        rate_limited_label_ = new QLabel(gt("ERROR: Your IP has been rate-limited"), recognize_group);
        describe_widget(no_network_label_, "network-unreachable-status", no_network_label_->text(), gt("Network connectivity warning."));
        describe_widget(rate_limited_label_, "rate-limited-status", rate_limited_label_->text(), gt("Shazam request rate limit warning."));
        no_network_label_->setStyleSheet(QStringLiteral("color: #8a6d00; font-weight: 600;"));
        rate_limited_label_->setStyleSheet(QStringLiteral("color: #8a6d00; font-weight: 700;"));
        no_network_label_->setVisible(false);
        rate_limited_label_->setVisible(false);

        auto *file_label = new QLabel(gt("Recognize from file"), recognize_group);
        bind_label(file_label, recognize_file_button_);
        recognize_layout->addWidget(file_label, 0, 0);
        recognize_layout->addWidget(recognize_file_button_, 0, 1);
        recognize_layout->addWidget(busy_bar_, 1, 0, 1, 2);
        recognize_layout->addWidget(microphone_check_, 2, 0, 1, 2);
        recognize_layout->addWidget(loopback_check_, 3, 0, 1, 2);
        recognize_layout->addWidget(no_network_label_, 4, 0, 1, 2);
        recognize_layout->addWidget(rate_limited_label_, 5, 0, 1, 2);

        connect(microphone_check_, &QCheckBox::toggled, this, [this](bool checked) {
            if (checked) {
                set_recording_mode(RecordingMicrophone);
                emit_recording_mode_changed(RecordingMicrophone);
            } else if (!loopback_check_->isChecked()) {
                set_recording_mode(RecordingOff);
                emit_recording_mode_changed(RecordingOff);
            }
        });
        connect(loopback_check_, &QCheckBox::toggled, this, [this](bool checked) {
            if (checked) {
                set_recording_mode(RecordingLoopback);
                emit_recording_mode_changed(RecordingLoopback);
            } else if (!microphone_check_->isChecked()) {
                set_recording_mode(RecordingOff);
                emit_recording_mode_changed(RecordingOff);
            }
        });

        results_group_ = new QGroupBox(gt("Recognition results"), left_column);
        describe_widget(results_group_, "recognition-results-group", gt("Recognition results"), gt("The most recently recognized song."));
        auto *results_layout = new QVBoxLayout(results_group_);
        result_title_ = new QLabel(QStringLiteral("Artist - Song name"), results_group_);
        result_title_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        result_title_->setStyleSheet(QStringLiteral("font-weight: 700;"));
        describe_widget(result_title_, "recognized-song-label", gt("Recognized song"), gt("No song has been recognized yet."));
        result_cover_ = new QLabel(results_group_);
        result_cover_->setAlignment(Qt::AlignHCenter);
        describe_widget(result_cover_, "recognized-album-cover", gt("Album cover"));
        search_result_button_ = new QPushButton(gt("Search on YouTube"), results_group_);
        describe_widget(search_result_button_, "search-result-button", gt("Search recognized song on YouTube"), gt("Open YouTube search results for the recognized song."));
        search_result_button_->setEnabled(false);
        connect(search_result_button_, &QPushButton::clicked, this, [this]() {
            open_youtube_search(result_title_->text());
        });
        results_layout->addWidget(result_title_);
        results_layout->addWidget(result_cover_);
        results_layout->addWidget(search_result_button_);
        results_group_->setVisible(false);

        left_layout->addWidget(recognize_group);
        left_layout->addWidget(results_group_);
        left_layout->addStretch(1);

        auto *right_column = new QWidget(page);
        auto *right_layout = new QVBoxLayout(right_column);
        right_layout->setContentsMargins(0, 0, 0, 0);
        right_layout->setSpacing(14);

        audio_input_group_ = new QGroupBox(gt("Audio input"), right_column);
        describe_widget(audio_input_group_, "audio-input-group", gt("Audio input"), gt("Audio device and live input volume."));
        auto *audio_layout = new QGridLayout(audio_input_group_);
        device_combo_ = new QComboBox(audio_input_group_);
        auto *refresh_button = new QPushButton(gt("Refresh available devices"), audio_input_group_);
        volume_label_ = new QLabel(gt("Volume:"), audio_input_group_);
        volume_bar_ = new QProgressBar(audio_input_group_);
        volume_bar_->setRange(0, 100);
        volume_bar_->setFormat(QStringLiteral("%p%"));
        describe_widget(device_combo_, "audio-device-combo", gt("Audio input device"), gt("Selected device used for microphone or speaker recognition."));
        describe_widget(refresh_button, "refresh-devices-button", gt("Refresh available devices"), gt("Reload the list of audio input devices."));
        describe_widget(volume_bar_, "audio-volume-meter", gt("Audio input volume"), gt("Current input volume level."));
        auto *device_label = new QLabel(gt("Device"), audio_input_group_);
        bind_label(device_label, device_combo_);
        bind_label(volume_label_, volume_bar_);
        audio_layout->addWidget(device_label, 0, 0);
        audio_layout->addWidget(device_combo_, 0, 1);
        audio_layout->addWidget(refresh_button, 0, 2);
        audio_layout->addWidget(volume_label_, 1, 0);
        audio_layout->addWidget(volume_bar_, 1, 1, 1, 2);
        audio_input_group_->setVisible(false);
        connect(refresh_button, &QPushButton::clicked, this, [this]() {
            if (callbacks_.refresh_devices) {
                callbacks_.refresh_devices(callbacks_.userdata);
            }
        });
        connect(device_combo_, &QComboBox::currentIndexChanged, this, [this](int index) {
            if (callbacks_.device_selected && index >= 0) {
                callbacks_.device_selected(callbacks_.userdata, index);
            }
        });

        auto *history_group = new QGroupBox(gt("Recognition history"), right_column);
        describe_widget(history_group, "history-group", gt("Recognition history"), gt("Songs recognized during previous requests."));
        auto *history_layout = new QVBoxLayout(history_group);
        history_table_ = build_table(history_group, "history-table", gt("Recognition history"), gt("Recognized songs with their album and recognition date."));
        connect_history_menu(history_table_);
        auto *history_buttons = new QHBoxLayout();
        auto *export_button = new QPushButton(gt("Export to CSV"), history_group);
        auto *wipe_button = new QPushButton(gt("Delete history"), history_group);
        describe_widget(export_button, "export-history-button", gt("Export recognition history to CSV"), gt("Open the recognition history CSV file."));
        describe_widget(wipe_button, "delete-history-button", gt("Delete recognition history"), gt("Remove all songs from recognition history."));
        history_buttons->addWidget(export_button);
        history_buttons->addWidget(wipe_button);
        history_buttons->addStretch(1);
        connect(export_button, &QPushButton::clicked, this, [this]() { open_local_file(history_csv_path_); });
        connect(wipe_button, &QPushButton::clicked, this, [this]() {
            if (QMessageBox::question(this, QStringLiteral("SongRec"), gt("Are you sure you want to wipe history?")) == QMessageBox::Yes) {
                if (callbacks_.wipe_history) {
                    callbacks_.wipe_history(callbacks_.userdata);
                }
            }
        });
        history_layout->addWidget(history_table_);
        history_layout->addLayout(history_buttons);

        right_layout->addWidget(audio_input_group_);
        right_layout->addWidget(history_group, 1);

        auto *splitter = new QSplitter(Qt::Horizontal, page);
        splitter->addWidget(left_column);
        splitter->addWidget(right_column);
        splitter->setStretchFactor(0, 1);
        splitter->setStretchFactor(1, 1);
        layout->addWidget(splitter);

        return page;
    }

    QWidget *build_favorites_page() {
        auto *page = new QWidget(this);
        page->setObjectName(QStringLiteral("favorites-page"));
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(14, 14, 14, 14);
        favorites_table_ = build_table(page, "favorites-table", gt("Favorite songs"), gt("Saved favorite songs with their album and recognition date."));
        connect_favorites_menu(favorites_table_);
        auto *buttons = new QHBoxLayout();
        auto *export_button = new QPushButton(gt("Export to CSV"), page);
        describe_widget(export_button, "export-favorites-button", gt("Export favorite songs to CSV"), gt("Open the favorites CSV file."));
        connect(export_button, &QPushButton::clicked, this, [this]() { open_local_file(favorites_csv_path_); });
        buttons->addWidget(export_button);
        buttons->addStretch(1);
        layout->addWidget(favorites_table_);
        layout->addLayout(buttons);
        return page;
    }

    QWidget *build_settings_page(const SongRecQtOptions &options) {
        auto *scroll = new QScrollArea(this);
        describe_widget(scroll, "settings-scroll-area", gt("Settings"));
        scroll->setWidgetResizable(true);
        auto *page = new QWidget(scroll);
        page->setObjectName(QStringLiteral("settings-page"));
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(14);

        auto *general_group = new QGroupBox(gt("General preferences"), page);
        describe_widget(general_group, "general-preferences-group", gt("General preferences"));
        auto *general_layout = new QVBoxLayout(general_group);
        auto *notifications = new QCheckBox(gt("Show notifications"), general_group);
        notifications->setToolTip(gt("Notify when a new song is recognized or network error is encountered"));
        describe_widget(notifications, "notifications-checkbox", gt("Show notifications"), notifications->toolTip());
        notifications->setChecked(options.notifications_enabled != 0);
        auto *mpris = new QCheckBox(gt("Enable MPRIS"), general_group);
        mpris->setToolTip(gt("MPRIS will display information about recognized songs in places like the GNOME or KDE control panel"));
        describe_widget(mpris, "mpris-checkbox", gt("Enable MPRIS"), mpris->toolTip());
        mpris->setChecked(options.mpris_enabled != 0);
        mpris->setVisible(options.mpris_available != 0);
        auto *systray = new QCheckBox(gt("Minimize to system tray"), general_group);
        systray->setToolTip(gt("When closing the window, minimize to system tray using Qt instead of closing the app."));
        describe_widget(systray, "systray-checkbox", gt("Minimize to system tray"), systray->toolTip());
        systray->setChecked(options.systray_enabled != 0);
        auto *no_duplicates = new QCheckBox(gt("No duplicates in history"), general_group);
        no_duplicates->setToolTip(gt("Bump a song to the top of the history list and remove the former entry when the same song is detected multiple times"));
        describe_widget(no_duplicates, "no-duplicates-checkbox", gt("No duplicates in history"), no_duplicates->toolTip());
        no_duplicates->setChecked(options.no_duplicates_enabled != 0);
        general_layout->addWidget(notifications);
        general_layout->addWidget(mpris);
        general_layout->addWidget(systray);
        general_layout->addWidget(no_duplicates);

        connect(notifications, &QCheckBox::toggled, this, [this](bool value) {
            emit_bool_preference(BoolPreferenceNotifications, value);
        });
        connect(mpris, &QCheckBox::toggled, this, [this](bool value) {
            emit_bool_preference(BoolPreferenceMpris, value);
        });
        connect(systray, &QCheckBox::toggled, this, [this](bool value) {
            set_systray_enabled(value);
            emit_bool_preference(BoolPreferenceSystray, value);
        });
        connect(no_duplicates, &QCheckBox::toggled, this, [this](bool value) {
            emit_bool_preference(BoolPreferenceNoDuplicates, value);
        });

        auto *network_group = new QGroupBox(gt("Network preferences"), page);
        describe_widget(network_group, "network-preferences-group", gt("Network preferences"));
        auto *network_layout = new QFormLayout(network_group);
        auto *interval = new QSpinBox(network_group);
        interval->setRange(1, 513);
        interval->setSuffix(gt(" seconds"));
        describe_widget(interval, "request-interval-spinbox", gt("Shazam interval between requests"), gt("Seconds between recognition requests."));
        interval->setValue(static_cast<int>(options.request_interval_secs));
        auto *buffer = new QSpinBox(network_group);
        buffer->setRange(1, 513);
        buffer->setSuffix(gt(" seconds"));
        describe_widget(buffer, "buffer-size-spinbox", gt("Shazam buffer size"), gt("Seconds of audio recorded before a recognition request."));
        buffer->setValue(static_cast<int>(options.buffer_size_secs));
        network_layout->addRow(gt("Shazam interval between requests in seconds"), interval);
        network_layout->addRow(gt("Shazam buffer size in seconds"), buffer);
        connect(interval, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
            emit_u64_preference(U64PreferenceRequestInterval, static_cast<uint64_t>(value));
        });
        connect(buffer, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
            emit_u64_preference(U64PreferenceBufferSize, static_cast<uint64_t>(value));
        });

        layout->addWidget(general_group);
        layout->addWidget(network_group);
        layout->addStretch(1);
        scroll->setWidget(page);
        return scroll;
    }

    QTableWidget *build_table(QWidget *parent, const char *object_name, const QString &accessible_name, const QString &accessible_description) {
        auto *table = new QTableWidget(0, 3, parent);
        table->setProperty("songrecAccessibleSummaryTable", true);
        table->setHorizontalHeaderLabels({gt("Song name"), gt("Album"), gt("Recognition date")});
        describe_widget(table, object_name, accessible_name, QStringLiteral("%1 %2")
                .arg(accessible_description, gt("Open the context menu on a selected row for copy, search, and edit actions.")));
        table->horizontalHeader()->setStretchLastSection(true);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        table->setContextMenuPolicy(Qt::CustomContextMenu);
        table->verticalHeader()->setVisible(false);
        return table;
    }

    void fill_table(QTableWidget *table, const std::vector<TableRecord> &records) {
        QSignalBlocker blocker(table);
        table->setRowCount(static_cast<int>(records.size()));
        const QString song_header = gt("Song name");
        const QString album_header = gt("Album");
        const QString recognition_date_header = gt("Recognition date");
        for (int row = 0; row < static_cast<int>(records.size()); ++row) {
            const TableRecord &record = records[static_cast<size_t>(row)];
            table->setItem(row, 0, make_table_item(song_header, record.song_name, record_description(record)));
            table->setItem(row, 1, make_table_item(album_header, record.album));
            table->setItem(row, 2, make_table_item(recognition_date_header, record.recognition_date));
        }
        table->resizeColumnsToContents();
        table->horizontalHeader()->setStretchLastSection(true);
        post_accessible_table_change(table);
    }

    void connect_history_menu(QTableWidget *table) {
        connect(table, &QTableWidget::customContextMenuRequested, this, [this, table](const QPoint &pos) {
            const int row = context_row(table, pos);
            if (row < 0 || row >= static_cast<int>(history_records_.size())) {
                return;
            }

            QMenu menu(table);
            add_common_record_actions(menu, history_records_[static_cast<size_t>(row)]);
            menu.addSeparator();
            menu.addAction(gt("Add to Favorites"), this, [this, row]() {
                if (callbacks_.add_favorite) {
                    callbacks_.add_favorite(callbacks_.userdata, row);
                }
            });
            menu.addAction(gt("Delete from History"), this, [this, row]() {
                if (callbacks_.remove_history) {
                    callbacks_.remove_history(callbacks_.userdata, row);
                }
            });
            menu.exec(table->viewport()->mapToGlobal(pos));
        });
    }

    void connect_favorites_menu(QTableWidget *table) {
        connect(table, &QTableWidget::customContextMenuRequested, this, [this, table](const QPoint &pos) {
            const int row = context_row(table, pos);
            if (row < 0 || row >= static_cast<int>(favorite_records_.size())) {
                return;
            }

            QMenu menu(table);
            add_common_record_actions(menu, favorite_records_[static_cast<size_t>(row)]);
            menu.addSeparator();
            menu.addAction(gt("Remove from Favorites"), this, [this, row]() {
                if (callbacks_.remove_favorite) {
                    callbacks_.remove_favorite(callbacks_.userdata, row);
                }
            });
            menu.exec(table->viewport()->mapToGlobal(pos));
        });
    }

    int context_row(QTableWidget *table, const QPoint &pos) {
        int row = table->rowAt(pos.y());
        if (row < 0) {
            row = table->currentRow();
        }
        if (row >= 0) {
            table->selectRow(row);
        }
        return row;
    }

    void add_common_record_actions(QMenu &menu, const TableRecord &record) {
        menu.addAction(gt("Copy artist and track"), this, [record]() { copy_text(record.song_name); });
        menu.addAction(gt("Copy artist"), this, [record]() { copy_text(artist_part(record.song_name)); });
        menu.addAction(gt("Copy track name"), this, [record]() { copy_text(track_part(record.song_name)); });
        menu.addAction(gt("Copy album"), this, [record]() { copy_text(record.album); });
        menu.addSeparator();
        menu.addAction(gt("Search on YouTube"), this, [record]() { open_youtube_search(record.song_name); });
    }

    void pick_file() {
        const QString path = QFileDialog::getOpenFileName(this, gt("Select a file to recognize"));
        if (!path.isEmpty() && callbacks_.recognize_file) {
            callbacks_.recognize_file(callbacks_.userdata, path.toUtf8().constData());
        }
    }

    static void open_youtube_search(const QString &query_string) {
        QUrl url(QStringLiteral("https://www.youtube.com/results"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("search_query"), query_string);
        url.setQuery(query);
        QDesktopServices::openUrl(url);
    }

    static void open_local_file(const QString &path) {
        if (!path.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        }
    }

    void show_about_dialog() {
        auto *dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(gt("About..."));
        describe_widget(dialog, "about-dialog", gt("About SongRec"));
        dialog->resize(680, 460);

        auto *layout = new QVBoxLayout(dialog);
        auto *title = new QLabel(QStringLiteral("<h2>SongRec</h2>"), dialog);
        describe_widget(title, "about-title-label", QStringLiteral("SongRec"));
        auto *details = new QLabel(
            QStringLiteral("Version %1<br/>Marin Moulinier - Fossplant.re<br/>"
                           "<a href=\"https://songrec.fossplant.re/\">https://songrec.fossplant.re/</a>")
                .arg(version_),
            dialog
        );
        describe_widget(details, "about-details-label", gt("SongRec application details"));
        details->setTextInteractionFlags(Qt::TextBrowserInteraction);
        details->setFocusPolicy(Qt::StrongFocus);
        details->setOpenExternalLinks(true);

        auto *debug = new QTextEdit(dialog);
        describe_widget(debug, "debug-information-text", gt("Debug information"), gt("Runtime and dependency information useful for troubleshooting."));
        debug->setReadOnly(true);
        debug->setPlainText(debug_log_);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);

        layout->addWidget(title);
        layout->addWidget(details);
        auto *debug_label = new QLabel(gt("Debug information"), dialog);
        bind_label(debug_label, debug);
        layout->addWidget(debug_label);
        layout->addWidget(debug, 1);
        layout->addWidget(buttons);
        dialog->show();
    }

    void build_tray() {
        if (!QSystemTrayIcon::isSystemTrayAvailable()) {
            return;
        }

        tray_icon_ = new QSystemTrayIcon(this);
        if (!icon_path_.isEmpty()) {
            tray_icon_->setIcon(QIcon(icon_path_));
        } else {
            tray_icon_->setIcon(windowIcon());
        }
        tray_icon_->setToolTip(QStringLiteral("SongRec"));

        auto *menu = new QMenu(this);
        menu->addAction(gt("Show window"), this, [this]() {
            show();
            raise();
            activateWindow();
        });
        menu->addAction(gt("Quit"), qApp, &QApplication::quit);
        tray_icon_->setContextMenu(menu);

        connect(tray_icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                show();
                raise();
                activateWindow();
            }
        });
    }

    void set_systray_enabled(bool enabled) {
        systray_enabled_ = enabled;
        if (tray_icon_) {
            tray_icon_->setVisible(enabled);
        }
    }

    void emit_recording_mode_changed(int mode) {
        if (callbacks_.recording_mode_changed) {
            callbacks_.recording_mode_changed(callbacks_.userdata, mode);
        }
    }

    void emit_bool_preference(int key, bool value) {
        if (callbacks_.update_bool_preference) {
            callbacks_.update_bool_preference(callbacks_.userdata, key, value ? 1 : 0);
        }
    }

    void emit_u64_preference(int key, uint64_t value) {
        if (callbacks_.update_u64_preference) {
            callbacks_.update_u64_preference(callbacks_.userdata, key, value);
        }
    }

    SongRecQtCallbacks callbacks_{};
    QString icon_path_;
    QString history_csv_path_;
    QString favorites_csv_path_;
    QString version_;
    QString debug_log_;
    bool systray_enabled_ = false;
    int recording_mode_ = RecordingOff;
    std::vector<DeviceRecord> devices_;
    std::vector<TableRecord> history_records_;
    std::vector<TableRecord> favorite_records_;

    QPushButton *recognize_file_button_ = nullptr;
    QProgressBar *busy_bar_ = nullptr;
    QCheckBox *microphone_check_ = nullptr;
    QCheckBox *loopback_check_ = nullptr;
    QLabel *no_network_label_ = nullptr;
    QLabel *rate_limited_label_ = nullptr;
    QGroupBox *results_group_ = nullptr;
    QLabel *result_title_ = nullptr;
    QLabel *result_cover_ = nullptr;
    QPushButton *search_result_button_ = nullptr;
    QGroupBox *audio_input_group_ = nullptr;
    QComboBox *device_combo_ = nullptr;
    QLabel *volume_label_ = nullptr;
    QProgressBar *volume_bar_ = nullptr;
    QTableWidget *history_table_ = nullptr;
    QTableWidget *favorites_table_ = nullptr;
    QSystemTrayIcon *tray_icon_ = nullptr;
};

SongRecWindow *g_window = nullptr;

template <typename Func>
void run_on_window(Func func) {
    SongRecWindow *window = g_window;
    if (!window) {
        return;
    }
    QMetaObject::invokeMethod(
        window,
        [window, func]() {
            if (g_window == window) {
                func(window);
            }
        },
        Qt::QueuedConnection
    );
}

std::vector<DeviceRecord> copy_devices(const SongRecQtDevice *devices, size_t count) {
    std::vector<DeviceRecord> copied;
    copied.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        copied.push_back(DeviceRecord{
            from_cstr(devices[i].display_name),
            from_cstr(devices[i].inner_name),
            devices[i].is_monitor != 0,
        });
    }
    return copied;
}

std::vector<TableRecord> copy_records(const SongRecQtRecord *records, size_t count) {
    std::vector<TableRecord> copied;
    copied.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        copied.push_back(TableRecord{
            from_cstr(records[i].song_name),
            from_cstr(records[i].album),
            from_cstr(records[i].track_key),
            from_cstr(records[i].release_year),
            from_cstr(records[i].genre),
            from_cstr(records[i].recognition_date),
        });
    }
    return copied;
}

} // namespace

extern "C" int32_t songrec_qt_run(SongRecQtCallbacks callbacks, SongRecQtOptions options) {
    int argc = 1;
    char app_name[] = "songrec";
    char *argv[] = {app_name, nullptr};

    suppress_known_qt_atspi_noise();
    QApplication application(argc, argv);
    QApplication::setApplicationName(QStringLiteral("SongRec"));
    QApplication::setApplicationDisplayName(QStringLiteral("SongRec"));
    QApplication::setApplicationVersion(from_cstr(options.version));
    QApplication::setOrganizationName(QStringLiteral("Fossplant"));
    QGuiApplication::setDesktopFileName(QStringLiteral("re.fossplant.songrec"));
    QApplication::setQuitOnLastWindowClosed(true);
    install_accessible_factory();

    SongRecWindow window(callbacks, options);
    g_window = &window;
    window.emit_ready();
    window.show();
    const int result = application.exec();
    g_window = nullptr;
    return result;
}

extern "C" void songrec_qt_quit() {
    QMetaObject::invokeMethod(qApp, []() { QApplication::quit(); }, Qt::QueuedConnection);
}

extern "C" void songrec_qt_show_window() {
    run_on_window([](SongRecWindow *window) {
        window->show();
        window->raise();
        window->activateWindow();
    });
}

extern "C" void songrec_qt_set_busy(int32_t busy) {
    run_on_window([busy](SongRecWindow *window) { window->set_busy(busy != 0); });
}

extern "C" void songrec_qt_set_devices(
    const SongRecQtDevice *devices,
    size_t count,
    int32_t selected_index,
    int32_t recording_mode
) {
    auto copied = std::make_shared<std::vector<DeviceRecord>>(copy_devices(devices, count));
    run_on_window([copied, selected_index, recording_mode](SongRecWindow *window) {
        window->set_devices(*copied, selected_index, recording_mode);
    });
}

extern "C" void songrec_qt_set_recording_mode(int32_t recording_mode) {
    run_on_window([recording_mode](SongRecWindow *window) { window->set_recording_mode(recording_mode); });
}

extern "C" void songrec_qt_set_volume(float percent) {
    run_on_window([percent](SongRecWindow *window) { window->set_volume(percent); });
}

extern "C" void songrec_qt_set_network_status(int32_t reachable) {
    run_on_window([reachable](SongRecWindow *window) { window->set_network_status(reachable != 0); });
}

extern "C" void songrec_qt_set_rate_limited(int32_t rate_limited) {
    run_on_window([rate_limited](SongRecWindow *window) { window->set_rate_limited(rate_limited != 0); });
}

extern "C" void songrec_qt_set_result(
    const char *song_name,
    const char *album_name,
    const uint8_t *cover_image,
    size_t cover_image_len
) {
    const QString copied_song_name = from_cstr(song_name);
    const QString copied_album_name = from_cstr(album_name);
    QByteArray copied_cover;
    if (cover_image && cover_image_len > 0) {
        copied_cover = QByteArray(
            reinterpret_cast<const char *>(cover_image),
            static_cast<qsizetype>(cover_image_len)
        );
    }
    run_on_window([copied_song_name, copied_album_name, copied_cover](SongRecWindow *window) {
        window->set_result(copied_song_name, copied_album_name, copied_cover);
    });
}

extern "C" void songrec_qt_set_history(const SongRecQtRecord *records, size_t count) {
    auto copied = std::make_shared<std::vector<TableRecord>>(copy_records(records, count));
    run_on_window([copied](SongRecWindow *window) { window->set_history(*copied); });
}

extern "C" void songrec_qt_set_favorites(const SongRecQtRecord *records, size_t count) {
    auto copied = std::make_shared<std::vector<TableRecord>>(copy_records(records, count));
    run_on_window([copied](SongRecWindow *window) { window->set_favorites(*copied); });
}

extern "C" void songrec_qt_set_debug_log(const char *log_text) {
    const QString copied_log = from_cstr(log_text);
    run_on_window([copied_log](SongRecWindow *window) { window->set_debug_log(copied_log); });
}

extern "C" void songrec_qt_alert(const char *title, const char *body) {
    const QString copied_title = from_cstr(title);
    const QString copied_body = from_cstr(body);
    run_on_window([copied_title, copied_body](SongRecWindow *window) { window->alert(copied_title, copied_body); });
}

extern "C" void songrec_qt_notify(const char *title, const char *body) {
    const QString copied_title = from_cstr(title);
    const QString copied_body = from_cstr(body);
    run_on_window([copied_title, copied_body](SongRecWindow *window) { window->notify(copied_title, copied_body); });
}
