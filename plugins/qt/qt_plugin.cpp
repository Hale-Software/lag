// The Qt interface. It only talks to PlayerControl, so the player never sees Qt.
#include "lag_plugin.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMatrix4x4>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QProgressDialog>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

    // ---------------------------------------------------------------- video picture

    // Uploads the three YUV planes as textures; a small shader on the graphics card
    // turns them into RGB and scales them.
    class VideoWidget final : public QOpenGLWidget, private QOpenGLFunctions {
    public:
        std::function<void()> onDoubleClick;

        explicit VideoWidget(QWidget* parent) : QOpenGLWidget(parent) {
            setMinimumSize(320, 180);
            setMouseTracking(true);
        }
        ~VideoWidget() override {
            makeCurrent();  // textures belong to this widget's OpenGL context
            if (textures_[0]) glDeleteTextures(3, textures_);
            program_.reset();
            doneCurrent();
        }

        void show(Picture picture, float aspect, double rotation) {
            picture_ = std::move(picture);
            aspect_ = aspect;
            rotation_ = rotation;
            needsUpload_ = true;
            update();  // ask Qt to call paintGL() soon
        }
        void clear() {
            picture_ = {};
            needsUpload_ = false;
            update();
        }

    protected:
        void initializeGL() override {
            initializeOpenGLFunctions();
            program_ = std::make_unique<QOpenGLShaderProgram>();
            program_->addShaderFromSourceCode(QOpenGLShader::Vertex, R"(
            attribute highp vec2 corner;
            uniform highp mat4 place;
            varying highp vec2 uv;
            void main() {
                uv = corner * 0.5 + 0.5;
                gl_Position = place * vec4(corner, 0.0, 1.0);
            })");
            program_->addShaderFromSourceCode(QOpenGLShader::Fragment, R"(
            uniform sampler2D planeY, planeU, planeV;
            uniform mediump mat3 toRgb;
            uniform mediump vec3 offset;
            varying highp vec2 uv;
            void main() {
                mediump vec3 yuv = vec3(texture2D(planeY, uv).r, texture2D(planeU, uv).r, texture2D(planeV, uv).r);
                gl_FragColor = vec4(toRgb * (yuv - offset), 1.0);
            })");
            program_->bindAttributeLocation("corner", 0);
            if (!program_->link()) qWarning("Shader: %s", qPrintable(program_->log()));

            glGenTextures(3, textures_);
            for (GLuint t : textures_) {
                glBindTexture(GL_TEXTURE_2D, t);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            needsUpload_ = picture_.width > 0;
        }

        void paintGL() override {
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (picture_.width <= 0 || aspect_ <= 0 || !program_->bind()) return;

            for (int i = 0; i < 3; ++i) {
                glActiveTexture(GL_TEXTURE0 + i);
                glBindTexture(GL_TEXTURE_2D, textures_[i]);
                if (!needsUpload_) continue;
                int w = i ? (picture_.width + 1) / 2 : picture_.width;
                int h = i ? (picture_.height + 1) / 2 : picture_.height;
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glPixelStorei(GL_UNPACK_ROW_LENGTH, picture_.stride[i]);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, picture_.plane[i]);
            }
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glActiveTexture(GL_TEXTURE0);
            needsUpload_ = false;

            program_->setUniformValue("planeY", 0);
            program_->setUniformValue("planeU", 1);
            program_->setUniformValue("planeV", 2);
            program_->setUniformValue("place", placement());
            setColors();

            static const GLfloat corners[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
            program_->enableAttributeArray(0);
            program_->setAttributeArray(0, GL_FLOAT, corners, 2);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            program_->disableAttributeArray(0);
            program_->release();
        }

        void mouseDoubleClickEvent(QMouseEvent*) override { if (onDoubleClick) onDoubleClick(); }

    private:
        // Fit inside the widget without stretching, turned if the file says so.
        QMatrix4x4 placement() const {
            const float w = float(width()), h = float(height());
            const bool sideways = std::abs(std::fmod(rotation_, 180.0)) > 45;
            const float boxW = sideways ? h : w, boxH = sideways ? w : h;
            const float dw = std::min(boxW, boxH * aspect_), dh = dw / aspect_;
            QMatrix4x4 m;
            m.ortho(0, w, h, 0, -1, 1);
            m.translate(w / 2, h / 2);
            m.rotate(float(rotation_), 0, 0, 1);
            m.scale(dw / 2, dh / 2);
            return m;
        }

        void setColors() {
            // Files often leave the color matrix out; HD is then BT.709 by convention.
            ColorMatrix c = picture_.matrix;
            if (c == ColorMatrix::Unspecified) c = picture_.height >= 720 ? ColorMatrix::Bt709 : ColorMatrix::Bt601;
            const float kr = c == ColorMatrix::Bt709 ? 0.2126f : c == ColorMatrix::Bt2020 ? 0.2627f : 0.299f;
            const float kb = c == ColorMatrix::Bt709 ? 0.0722f : c == ColorMatrix::Bt2020 ? 0.0593f : 0.114f;
            const float kg = 1 - kr - kb;
            const float y = picture_.fullRange ? 1.0f : 255.0f / 219, uv = picture_.fullRange ? 1.0f : 255.0f / 224;
            const float rows[9] = {
                y, 0, 2 * (1 - kr) * uv,
                y, -2 * kb * (1 - kb) / kg * uv, -2 * kr * (1 - kr) / kg * uv,
                y, 2 * (1 - kb) * uv, 0 };
            program_->setUniformValue("toRgb", QMatrix3x3(rows));
            program_->setUniformValue("offset", QVector3D(picture_.fullRange ? 0 : 16 / 255.0f, 128 / 255.0f, 128 / 255.0f));
        }

        std::unique_ptr<QOpenGLShaderProgram> program_;
        GLuint textures_[3] = {};
        Picture picture_;
        float aspect_ = 0;
        double rotation_ = 0;
        bool needsUpload_ = false;
    };

    // A slider that jumps to where you click instead of stepping towards it.
    class JumpSlider final : public QSlider {
    public:
        using QSlider::QSlider;

    protected:
        void mousePressEvent(QMouseEvent* e) override {
            if (e->button() == Qt::LeftButton) {
                int v = QStyle::sliderValueFromPosition(minimum(), maximum(), int(e->position().x()), width());
                setSliderPosition(v);
                emit sliderMoved(v);
            }
            QSlider::mousePressEvent(e);  // then carry on as a normal drag
        }
    };

    QString timeText(double seconds) {
        int s = int(seconds);
        return QString("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
    }

    // ------------------------------------------------------------------- log window

    // Shows the player's log and follows it while open.
    class LogWindow final : public QWidget {
    public:
        explicit LogWindow(QWidget* parent) : QWidget(parent, Qt::Window) {
            setWindowTitle("Log - LAG");
            resize(900, 450);

            level_ = new QComboBox(this);
            level_->addItem("Errors", int(LogLevel::Error));
            level_->addItem("Errors and warnings", int(LogLevel::Warning));
            level_->addItem("Normal", int(LogLevel::Info));
            level_->addItem("Everything", int(LogLevel::Debug));
            level_->setCurrentIndex(2);
            connect(level_, &QComboBox::currentIndexChanged, this, [this] { rebuild(); });
            search_ = new QLineEdit(this);
            search_->setPlaceholderText("Show only lines with...");
            search_->setClearButtonEnabled(true);
            connect(search_, &QLineEdit::textChanged, this, [this] { rebuild(); });

            text_ = new QPlainTextEdit(this);
            text_->setReadOnly(true);
            text_->setLineWrapMode(QPlainTextEdit::NoWrap);
            text_->setMaximumBlockCount(5000);
            text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

            auto* row = new QHBoxLayout;
            row->addWidget(level_);
            row->addWidget(search_, 1);
            auto button = [&](const QString& label, auto onClick) {
                auto* b = new QPushButton(label, this);
                connect(b, &QPushButton::clicked, this, onClick);
                row->addWidget(b);
                };
            button("&Copy all", [this] { QApplication::clipboard()->setText(text_->toPlainText()); });
            button("&Save...", [this] { save(); });
            button("C&lear", [this] {  // only here: a log file keeps everything
                start_ = next_;
                rebuild();
                });
            auto* column = new QVBoxLayout(this);
            column->addLayout(row);
            column->addWidget(text_);

            auto* close = new QAction(this);
            close->setShortcut(QKeySequence(Qt::Key_Escape));
            connect(close, &QAction::triggered, this, &QWidget::close);
            addAction(close);

            timer_.setInterval(200);
            connect(&timer_, &QTimer::timeout, this, [this] { addNew(); });
        }

    protected:
        void showEvent(QShowEvent*) override {
            addNew();
            timer_.start();
        }
        void hideEvent(QHideEvent*) override { timer_.stop(); }

    private:
        void rebuild() {
            next_ = start_;
            text_->clear();
            addNew();
        }

        void addNew() {
            const std::vector<LogEntry> entries = theLog->read(next_);
            if (entries.empty()) return;
            QScrollBar* bar = text_->verticalScrollBar();
            const bool follow = bar->value() == bar->maximum();  // not while reading older lines

            const int level = level_->currentData().toInt();
            const bool dark = palette().color(QPalette::Base).lightness() < 128;
            QTextCursor cursor(text_->document());  // leaves the user's selection alone
            cursor.movePosition(QTextCursor::End);
            cursor.beginEditBlock();
            for (const LogEntry& e : entries) {
                if (int(e.level) > level) continue;
                const QString line = QString::fromStdString(logLine(e));
                if (!line.contains(search_->text(), Qt::CaseInsensitive)) continue;
                QTextCharFormat format;
                if (e.level == LogLevel::Error) format.setForeground(QColor(dark ? "#ff7b72" : "#c42b1c"));
                if (e.level == LogLevel::Warning) format.setForeground(QColor(dark ? "#e3b341" : "#8a5a00"));
                if (e.level == LogLevel::Debug) format.setForeground(palette().color(QPalette::PlaceholderText));
                if (!text_->document()->isEmpty()) cursor.insertBlock();
                cursor.insertText(line, format);
            }
            cursor.endEditBlock();
            if (follow) bar->setValue(bar->maximum());
        }

        void save() {
            const QString path = QFileDialog::getSaveFileName(this, "Save log", "lag-log.txt", "Text files (*.txt);;All files (*)");
            if (path.isEmpty()) return;
            QFile file(path);
            const QByteArray bytes = text_->toPlainText().toUtf8() + '\n';
            if (!file.open(QIODevice::WriteOnly | QIODevice::Text) || file.write(bytes) != bytes.size() || !file.flush())
                QMessageBox::warning(this, "LAG", "Can't save the log: " + file.errorString());
        }

        QComboBox* level_ = nullptr;
        QLineEdit* search_ = nullptr;
        QPlainTextEdit* text_ = nullptr;
        QTimer timer_;
        uint64_t start_ = 0, next_ = 0;  // first message to show, and first not yet shown
    };

    // Qt's own warnings belong in the log too.
    void onQtMessage(QtMsgType type, const QMessageLogContext&, const QString& text) {
        theLog->write(type == QtDebugMsg ? LogLevel::Debug
            : type == QtInfoMsg ? LogLevel::Info
            : type == QtWarningMsg ? LogLevel::Warning
            : LogLevel::Error, "qt", text.toStdString());
    }

    // ------------------------------------------------------------------ main window

    class MainWindow final : public QMainWindow {
    public:
        MainWindow(PlayerControl& player, const LaunchInfo& info)
            : player_(player), loop_(info.loop), playAndExit_(info.playAndExit) {
            setWindowTitle("LAG");
            setAcceptDrops(true);
            resize(1100, 700);

            auto* center = new QWidget(this);
            auto* column = new QVBoxLayout(center);
            column->setContentsMargins(0, 0, 0, 0);
            column->setSpacing(0);
            video_ = new VideoWidget(center);
            video_->onDoubleClick = [this] { toggleFullscreen(); };
            column->addWidget(video_, 1);
            column->addWidget(buildControls());
            setCentralWidget(center);
            buildPlaylist();
            log_ = new LogWindow(this);
            buildMenus();

            // The heartbeat: moves the player on and refreshes the controls.
            connect(&timer_, &QTimer::timeout, this, [this] { tick(); });
            timer_.setTimerType(Qt::PreciseTimer);
            timer_.start(5);
        }

        void addFiles(const QStringList& paths, bool playFirst) {
            const int first = list_->count();
            for (const QString& p : paths) {
                auto* item = new QListWidgetItem(p.contains("://") ? p : QFileInfo(p).fileName(), list_);
                item->setData(Qt::UserRole, p);
                item->setToolTip(p);
            }
            if (playFirst && list_->count() > first) playRow(first);
        }

        void step(int by) { playRow(list_->currentRow() + by); }

        void toggleFullscreen() {
            const bool enter = !isFullScreen();
            if (enter) dockWasVisible_ = dock_->isVisible();
            menuBar()->setVisible(!enter);
            controls_->setVisible(!enter);
            dock_->setVisible(!enter && dockWasVisible_);
            if (enter) showFullScreen();
            else showNormal();
        }

    protected:
        void dragEnterEvent(QDragEnterEvent* e) override {
            if (e->mimeData()->hasUrls()) e->acceptProposedAction();
        }
        void dropEvent(QDropEvent* e) override {
            QStringList paths;
            for (const QUrl& u : e->mimeData()->urls()) paths << (u.isLocalFile() ? u.toLocalFile() : u.toString());
            addFiles(paths, true);
        }

    private:
        QWidget* buildControls() {
            controls_ = new QWidget(this);
            auto* row = new QHBoxLayout(controls_);
            row->setContentsMargins(8, 6, 8, 6);

            auto button = [&](QStyle::StandardPixmap icon, const QString& tip, auto onClick) {
                auto* b = new QToolButton(controls_);
                b->setIcon(style()->standardIcon(icon));
                b->setToolTip(tip);
                b->setAutoRaise(true);
                b->setFocusPolicy(Qt::NoFocus);  // so Space always means play/pause
                connect(b, &QToolButton::clicked, this, onClick);
                row->addWidget(b);
                return b;
                };
            button(QStyle::SP_MediaSkipBackward, "Previous (P)", [this] { playRow(list_->currentRow() - 1); });
            playButton_ = button(QStyle::SP_MediaPlay, "Play or pause (Space)", [this] { togglePause(); });
            button(QStyle::SP_MediaSkipForward, "Next (N)", [this] { playRow(list_->currentRow() + 1); });

            seekBar_ = new JumpSlider(Qt::Horizontal, controls_);
            seekBar_->setFocusPolicy(Qt::NoFocus);
            connect(seekBar_, &QSlider::sliderMoved, this, [this](int ms) { player_.seek(ms / 1000.0); });
            row->addWidget(seekBar_, 1);
            time_ = new QLabel(controls_);
            row->addWidget(time_);

            muteButton_ = button(QStyle::SP_MediaVolume, "Mute (M)", [this] { toggleMute(); });
            volume_ = new JumpSlider(Qt::Horizontal, controls_);
            volume_->setFocusPolicy(Qt::NoFocus);
            volume_->setRange(0, 150);
            volume_->setValue(int(std::lround(player_.volume() * 100)));
            volume_->setFixedWidth(110);
            connect(volume_, &QSlider::valueChanged, this, [this](int v) {
                player_.setVolume(v / 100.0f);
                volume_->setToolTip(QString("Volume %1%").arg(v));
                });
            row->addWidget(volume_);
            return controls_;
        }

        void buildPlaylist() {
            list_ = new QListWidget(this);
            list_->setFocusPolicy(Qt::NoFocus);
            connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* i) { playRow(list_->row(i)); });
            dock_ = new QDockWidget("Playlist", this);
            dock_->setWidget(list_);
            addDockWidget(Qt::RightDockWidgetArea, dock_);
            dock_->hide();
        }

        // Actions also carry the shortcuts. Adding them to the window keeps them
        // working in fullscreen, when the menu bar is hidden.
        QAction* add(QMenu* menu, const QString& text, const QKeySequence& key, std::function<void()> run) {
            auto* a = new QAction(text, this);
            a->setShortcut(key);
            connect(a, &QAction::triggered, this, std::move(run));
            menu->addAction(a);
            addAction(a);
            return a;
        }

        void buildMenus() {
            QMenu* media = menuBar()->addMenu("&Media");
            add(media, "&Open...", QKeySequence("O"), [this] {
                addFiles(QFileDialog::getOpenFileNames(this, "Open media"), true);
                });
            add(media, "&Add to playlist...", QKeySequence("Ctrl+O"), [this] {
                addFiles(QFileDialog::getOpenFileNames(this, "Add to playlist"), false);
                });
            media->addSeparator();
            add(media, "&Quit", QKeySequence("Ctrl+Q"), [this] { close(); });

            QMenu* playback = menuBar()->addMenu("&Playback");
            add(playback, "&Play / pause", QKeySequence(Qt::Key_Space), [this] { togglePause(); });
            add(playback, "Skip &back 5 s", QKeySequence(Qt::Key_Left), [this] { player_.seek(player_.position() - 5); });
            add(playback, "Skip &forward 5 s", QKeySequence(Qt::Key_Right), [this] { player_.seek(player_.position() + 5); });
            add(playback, "Pre&vious", QKeySequence("P"), [this] { playRow(list_->currentRow() - 1); });
            add(playback, "&Next", QKeySequence("N"), [this] { playRow(list_->currentRow() + 1); });

            QMenu* audio = menuBar()->addMenu("&Audio");
            add(audio, "Volume &up", QKeySequence(Qt::Key_Up), [this] { volume_->setValue(volume_->value() + 5); });
            add(audio, "Volume &down", QKeySequence(Qt::Key_Down), [this] { volume_->setValue(volume_->value() - 5); });
            add(audio, "&Mute", QKeySequence("M"), [this] { toggleMute(); });

            QMenu* view = menuBar()->addMenu("&View");
            add(view, "&Fullscreen", QKeySequence("F"), [this] { toggleFullscreen(); });
            add(view, "&Leave fullscreen", QKeySequence(Qt::Key_Escape), [this] { if (isFullScreen()) toggleFullscreen(); });
            view->addAction(dock_->toggleViewAction());
            add(view, "L&og", QKeySequence("Ctrl+L"), [this] {
                log_->show();
                log_->raise();
                log_->activateWindow();
                });
            QAction* top = add(view, "Always on &top", QKeySequence("T"), [] {});
            top->setCheckable(true);
            connect(top, &QAction::toggled, this, [this](bool on) {
                setWindowFlag(Qt::WindowStaysOnTopHint, on);
                QWidget::show();  // changing flags hides the window
                });

            QMenu* help = menuBar()->addMenu("&Help");
            updateAction_ = add(help, "Check for &updates...", {}, [this] {
                player_.checkForUpdate();
                updateStage_ = UpdateStage::Checking;  // so followUpdate() sees even a quick answer
                updateAction_->setEnabled(false);
                });
        }

        // Shows how the update the user asked for is going.
        void followUpdate() {
            const UpdateStatus status = player_.updateStatus();
            if (progress_ && status.stage == UpdateStage::Downloading) progress_->setValue(status.percent);
            if (status.stage == updateStage_) return;
            updateStage_ = status.stage;  // first, because the boxes below let tick() run again
            if (progress_ && status.stage != UpdateStage::Downloading) {
                progress_->deleteLater();
                progress_ = nullptr;
            }
            updateAction_->setEnabled(status.stage != UpdateStage::Checking && status.stage != UpdateStage::Downloading);

            switch (status.stage) {
            case UpdateStage::UpToDate:
                QMessageBox::information(this, "LAG", "You have the newest version of LAG.");
                break;
            case UpdateStage::Available:
                if (QMessageBox::question(this, "LAG", QString("LAG %1 is available. Download it and restart LAG?")
                        .arg(QString::fromStdString(status.version))) == QMessageBox::Yes) player_.downloadUpdate();
                break;
            case UpdateStage::Downloading:
                progress_ = new QProgressDialog("Downloading the new version...", "Cancel", 0, 100, this);
                progress_->setWindowTitle("LAG");
                progress_->setAutoClose(false);  // unpacking still comes after 100%
                progress_->setAutoReset(false);
                progress_->setMinimumDuration(0);
                connect(progress_, &QProgressDialog::canceled, this, [this] {
                    player_.cancelUpdate();
                    progress_->deleteLater();  // now, or setValue() would show it again
                    progress_ = nullptr;
                    });
                break;
            case UpdateStage::Ready:
                player_.installUpdate();
                close();
                break;
            case UpdateStage::Failed:
                QMessageBox::warning(this, "LAG", "Can't update LAG: " + QString::fromStdString(status.error));
                break;
            default: break;
            }
        }

        void playRow(int row) {
            if (row < 0 || row >= list_->count()) return;
            list_->setCurrentRow(row);
            video_->clear();
            const QString path = list_->item(row)->data(Qt::UserRole).toString();
            std::string error;
            if (player_.open(path.toUtf8().toStdString(), error)) {
                setWindowTitle(list_->item(row)->text() + " - LAG");
            }
            else {
                setWindowTitle("LAG");
                QMessageBox::warning(this, "LAG", QString::fromStdString(error));
            }
        }

        void togglePause() {
            if (!player_.hasMedia()) {
                playRow(std::max(0, list_->currentRow()));
            }
            else if (player_.ended()) {
                player_.seek(0);
                player_.setPaused(false);
            }
            else {
                player_.setPaused(!player_.paused());
            }
        }

        void toggleMute() {
            player_.setMuted(!player_.muted());
            showMuted();
        }

        void showMuted() {
            showsMuted_ = player_.muted();
            muteButton_->setIcon(style()->standardIcon(showsMuted_ ? QStyle::SP_MediaVolumeMuted : QStyle::SP_MediaVolume));
        }

        void tick() {
            if (auto picture = player_.update()) video_->show(std::move(*picture), player_.displayAspect(), player_.rotation());

            const bool ended = player_.ended();
            if (ended && !wasEnded_ && !player_.paused()) {
                const int next = list_->currentRow() + 1;
                if (next < list_->count()) return playRow(next);
                if (playAndExit_) {
                    close();
                    return;
                }
                if (loop_) return playRow(0);
            }
            wasEnded_ = ended;

            // In fullscreen, show the controls only while the pointer is at the bottom.
            if (isFullScreen()) {
                const QPoint p = mapFromGlobal(QCursor::pos());
                const bool want = rect().contains(p) && p.y() > height() - 70;
                if (controls_->isVisible() != want) controls_->setVisible(want);
            }

            const bool playing = player_.hasMedia() && !player_.paused() && !ended;
            if (playing != showsPause_) {
                showsPause_ = playing;
                playButton_->setIcon(style()->standardIcon(playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
            }
            // Redrawing the controls makes Qt redraw the whole window, so 10 times a
            // second is plenty. The video above still moves on at full speed.
            if (sinceControls_.isValid() && sinceControls_.elapsed() < 100) return;
            sinceControls_.start();
            const int total = int(player_.duration() * 1000);
            if (seekBar_->maximum() != total) seekBar_->setRange(0, total);
            if (!seekBar_->isSliderDown()) seekBar_->setValue(int(player_.position() * 1000));
            // The console can change these too, so follow the player.
            const int percent = int(std::lround(player_.volume() * 100));
            if (!volume_->isSliderDown() && volume_->value() != percent) volume_->setValue(percent);
            if (showsMuted_ != player_.muted()) showMuted();
            time_->setText(timeText(player_.position()) + " / " + timeText(player_.duration()));
            followUpdate();
        }

        PlayerControl& player_;
        const bool loop_, playAndExit_;
        VideoWidget* video_ = nullptr;
        QWidget* controls_ = nullptr;
        QToolButton* playButton_ = nullptr, * muteButton_ = nullptr;
        JumpSlider* seekBar_ = nullptr, * volume_ = nullptr;
        QLabel* time_ = nullptr;
        QAction* updateAction_ = nullptr;
        QProgressDialog* progress_ = nullptr;
        UpdateStage updateStage_ = UpdateStage::Idle;
        QListWidget* list_ = nullptr;
        QDockWidget* dock_ = nullptr;
        LogWindow* log_ = nullptr;
        QTimer timer_;
        QElapsedTimer sinceControls_;
        bool wasEnded_ = false, showsPause_ = false, showsMuted_ = false, dockWasVisible_ = false;
    };

    class QtInterface final : public Interface {
    public:
        int run(PlayerControl& player, const LaunchInfo& info) override {
            qInstallMessageHandler(onQtMessage);
            // Qt has plugins too (platforms/qwindows.dll). They sit beside this one.
            QCoreApplication::addLibraryPath(QString::fromStdString(info.pluginFolder));

            static int argc = 1;  // Qt keeps pointers to these for as long as it runs
            static char name[] = "LAG";
            static char* argv[] = { name, nullptr };
            QApplication app(argc, argv);
            QIcon icon(":/icons/lag_256.png");
            icon.addFile(":/icons/lag_32.png");  // a simpler drawing for small sizes
            app.setWindowIcon(icon);             // every window and dialog gets it
            MainWindow window(player, info);
            window.show();
            if (info.fullscreen) window.toggleFullscreen();

            QStringList files;
            for (const std::string& f : info.files) files << QString::fromStdString(f);
            window.addFiles(files, true);
            UiActions actions;
            actions.open = [&window](const std::string& p) { window.addFiles({ QString::fromStdString(p) }, true); };
            actions.enqueue = [&window](const std::string& p) { window.addFiles({ QString::fromStdString(p) }, false); };
            actions.next = [&window] { window.step(1); };
            actions.previous = [&window] { window.step(-1); };
            actions.quit = [&window] { window.close(); };
            actions.setFullscreen = [&window](bool on) { if (on != window.isFullScreen()) window.toggleFullscreen(); };
            player.setActions(std::move(actions));
            const int result = app.exec();
            player.setActions({});
            player.close();
            return result;
        }
    };
}  // namespace

// Beats the built-in SDL window (score 10).
LAG_PLUGIN(registry) {
    registry.addInterface("qt", 100, []() -> std::unique_ptr<Interface> { return std::make_unique<QtInterface>(); });
}
