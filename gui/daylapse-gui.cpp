// daylapse-gui — control panel for the daylapse screen capture loop.
// Native Qt6 Widgets app, no Q_OBJECT/moc: all wiring uses lambdas.
//
//   build: g++ -O2 -fPIC daylapse-gui.cpp $(pkg-config --cflags --libs Qt6Widgets) -o daylapse-gui
//
// The GUI never touches the capture loop directly. It starts, pauses, resumes and
// stops the systemd user unit `daylapse.service`, so the CLI stays the single
// implementation and the service keeps its restart behaviour.

#include <QtWidgets>
#include <QtGui>
#include <QProcess>
#include <QStandardPaths>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QRegularExpression>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>
#include <unistd.h>

namespace {

const QString kService = "daylapse.service";

QString run(const QString &cmd, int timeoutMs = 4000)
{
    QProcess p;
    p.start("/bin/bash", {"-lc", cmd});
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        return QString();
    }
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

QString homePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
}

QString framesDir() { return homePath() + "/Videos/daylapse/frames"; }
QString videosDir() { return homePath() + "/Videos/daylapse"; }
QString configFile() { return homePath() + "/.config/daylapse/config"; }

// Absolute socket path: Qt resolves a bare name against TMPDIR, so a launcher
// run, a terminal run with TMPDIR set and a systemd-started run would otherwise
// look for the socket in three different directories.
QString ipcSocketPath()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty())
        dir = "/tmp";
    return dir + "/daylapse-gui.sock";
}

int configInt(const QString &key, int fallback)
{
    QFile f(configFile());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return fallback;
    const QRegularExpression re("^\\s*" + key + "\\s*=\\s*(\\d+)\\s*$");
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine());
        const auto m = re.match(line);
        if (m.hasMatch())
            return m.captured(1).toInt();
    }
    return fallback;
}

QString configValue(const QString &key, const QString &fallback)
{
    QFile f(configFile());
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return fallback;
    const QRegularExpression re("^\\s*" + key + "\\s*=\\s*(\\S+)\\s*$");
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine());
        const auto m = re.match(line);
        if (m.hasMatch())
            return m.captured(1);
    }
    return fallback;
}

enum class State { Stopped, Running, Paused };

struct Snapshot {
    State state = State::Stopped;
    int framesToday = 0;
    QString newestAgo;
    bool serviceKnown = true;
};

Snapshot readState()
{
    Snapshot s;
    // One systemctl call for both properties: the poll runs every few seconds,
    // and three forked shells per tick show up in the CPU line.
    const QStringList lines =
        run("systemctl --user show -p ActiveState -p MainPID --value " + kService)
            .split('\n', Qt::SkipEmptyParts);
    if (lines.size() < 2)
        s.serviceKnown = false;
    const QString active = lines.value(0);
    const QString pid = lines.value(1);
    if (active != "active")
        s.state = State::Stopped;
    else if (!pid.isEmpty() && pid != "0")
        s.state = run("ps -o stat= -p " + pid).startsWith('T') ? State::Paused : State::Running;
    else
        s.state = State::Running;

    QDir dir(framesDir() + "/" + QDate::currentDate().toString("yyyy-MM-dd"));
    if (dir.exists()) {
        const auto files = dir.entryInfoList({"*.jpg"}, QDir::Files, QDir::Name);
        s.framesToday = files.size();
        if (!files.isEmpty()) {
            const QDateTime t = files.last().lastModified();
            const qint64 secs = t.secsTo(QDateTime::currentDateTime());
            if (secs < 90) s.newestAgo = "newest just now";
            else if (secs < 3600) s.newestAgo = QString("newest %1 min ago").arg(secs / 60);
            else s.newestAgo = QString("newest %1 h ago").arg(secs / 3600);
        }
    }
    return s;
}

QIcon stateIcon(State state, int size = 64)
{
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(size / 64.0, size / 64.0);

    // Self-contained badge: a light ring on a dark rounded square stays legible
    // on both light and dark panels, where a bare white ring would vanish.
    const QColor base = state == State::Stopped ? QColor(107, 114, 128)
                                                : QColor(43, 47, 54);
    p.setPen(Qt::NoPen);
    p.setBrush(base);
    p.drawRoundedRect(QRectF(2, 2, 60, 60), 14, 14);

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(245, 245, 245), 6));
    p.drawEllipse(QRectF(14, 12, 36, 36));
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(245, 245, 245));
    p.drawEllipse(QPointF(32, 30), 8, 8);

    if (state == State::Running) {
        p.setPen(QPen(base, 3));
        p.setBrush(QColor(232, 17, 35));   // red dot = capturing
        p.drawEllipse(QPointF(49, 15), 11, 11);
    } else if (state == State::Paused) {
        p.setPen(QPen(base, 3));
        p.setBrush(QColor(246, 172, 40));  // amber = paused
        p.drawEllipse(QPointF(49, 15), 10, 10);
    }
    return QIcon(pm);
}

} // namespace

class MainWindow : public QMainWindow
{
public:
    MainWindow()
    {
        setWindowTitle("daylapse");
        setWindowIcon(stateIcon(State::Stopped));
        resize(880, 560);

        auto *central = new QWidget(this);
        auto *outer = new QVBoxLayout(central);
        outer->setContentsMargins(16, 16, 16, 12);
        outer->setSpacing(12);

        // ---- status + controls -------------------------------------------------
        auto *statusRow = new QHBoxLayout;
        stateLabel_ = new QLabel(this);
        QFont f = stateLabel_->font();
        f.setPointSizeF(f.pointSizeF() * 1.35);
        f.setBold(true);
        stateLabel_->setFont(f);
        detailLabel_ = new QLabel(this);
        {
            QPalette pal = detailLabel_->palette();
            QColor c = pal.color(QPalette::WindowText);
            c.setAlphaF(0.72);
            pal.setColor(QPalette::WindowText, c);
            detailLabel_->setPalette(pal);
        }
        auto *statusBox = new QVBoxLayout;
        statusBox->setSpacing(2);
        statusBox->addWidget(stateLabel_);
        statusBox->addWidget(detailLabel_);
        statusRow->addLayout(statusBox, 1);

        intervalSpin_ = new QSpinBox(this);
        intervalSpin_->setRange(5, 3600);
        intervalSpin_->setSuffix(" s");
        intervalSpin_->setToolTip("Seconds between screenshots");
        intervalSpin_->setValue(configInt("interval", 60));
        intervalSpin_->setFixedWidth(96);
        auto *intervalBox = new QHBoxLayout;
        intervalBox->setSpacing(6);
        auto *intervalCap = new QLabel("Interval", this);
        intervalBox->addWidget(intervalCap, 0, Qt::AlignVCenter);
        intervalBox->addWidget(intervalSpin_, 0, Qt::AlignVCenter);
        statusRow->addLayout(intervalBox);
        outer->addLayout(statusRow);

        auto *buttonRow = new QHBoxLayout;
        startBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), "Start", this);
        pauseBtn_ = new QPushButton(QIcon::fromTheme("media-playback-pause"), "Pause", this);
        stopBtn_ = new QPushButton(QIcon::fromTheme("media-playback-stop"), "Stop", this);
        buttonRow->addWidget(startBtn_);
        buttonRow->addWidget(pauseBtn_);
        buttonRow->addWidget(stopBtn_);
        buttonRow->addStretch(1);
        outer->addLayout(buttonRow);

        // ---- folders -----------------------------------------------------------
        auto *folderRow = new QHBoxLayout;
        framesPath_ = new QLabel(framesDir(), this);
        framesPath_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *openFrames = new QPushButton(QIcon::fromTheme("folder-open"), "Frames folder", this);
        auto *openVideos = new QPushButton(QIcon::fromTheme("folder-videos"), "Videos folder", this);
        folderRow->addWidget(new QLabel("Frames:", this));
        folderRow->addWidget(framesPath_, 1);
        folderRow->addWidget(openFrames);
        folderRow->addWidget(openVideos);
        outer->addLayout(folderRow);

        // ---- lists -------------------------------------------------------------
        auto *split = new QSplitter(Qt::Horizontal, this);

        auto *framesBox = new QWidget(this);
        auto *framesLay = new QVBoxLayout(framesBox);
        framesLay->setContentsMargins(0, 0, 0, 0);
        framesTitle_ = new QLabel("Frames today", this);
        framesTitle_->setStyleSheet("font-weight: 600;");
        framesList_ = new QListWidget(this);
        framesList_->setAlternatingRowColors(true);
        framesList_->setToolTip("Double-click a frame to open it");
        framesLay->addWidget(framesTitle_);
        framesLay->addWidget(framesList_, 1);
        split->addWidget(framesBox);

        auto *videosBox = new QWidget(this);
        auto *videosLay = new QVBoxLayout(videosBox);
        videosLay->setContentsMargins(0, 0, 0, 0);
        auto *videosTitle = new QLabel("Videos", this);
        videosTitle->setStyleSheet("font-weight: 600;");
        videosList_ = new QListWidget(this);
        videosList_->setAlternatingRowColors(true);
        videosList_->setToolTip("Double-click a video to play it");
        auto *buildRow = new QHBoxLayout;
        dayCombo_ = new QComboBox(this);
        dayCombo_->setToolTip("Day to render");
        buildBtn_ = new QPushButton(QIcon::fromTheme("media-record"), "Build video", this);
        buildRow->addWidget(dayCombo_, 1);
        buildRow->addWidget(buildBtn_);
        videosLay->addWidget(videosTitle);
        videosLay->addWidget(videosList_, 1);
        videosLay->addLayout(buildRow);
        split->addWidget(videosBox);
        split->setSizes({360, 480});
        outer->addWidget(split, 1);

        setCentralWidget(central);
        statusBar()->showMessage("ready");

        // ---- tray --------------------------------------------------------------
        tray_ = new QSystemTrayIcon(stateIcon(State::Stopped), this);
        tray_->setToolTip("daylapse");
        auto *menu = new QMenu(this);
        actStart_ = menu->addAction(QIcon::fromTheme("media-playback-start"), "Start capture");
        actPause_ = menu->addAction(QIcon::fromTheme("media-playback-pause"), "Pause capture");
        actStop_ = menu->addAction(QIcon::fromTheme("media-playback-stop"), "Stop capture");
        menu->addSeparator();
        actBuild_ = menu->addAction(QIcon::fromTheme("media-record"), "Build today's video");
        actFrames_ = menu->addAction(QIcon::fromTheme("folder-open"), "Open frames folder");
        actVideos_ = menu->addAction(QIcon::fromTheme("folder-videos"), "Open videos folder");
        menu->addSeparator();
        actShow_ = menu->addAction("Show window");
        actQuit_ = menu->addAction(QIcon::fromTheme("application-exit"), "Quit");
        tray_->setContextMenu(menu);
        tray_->show();

        // Requests from later launches arrive here.
        server_ = new QLocalServer(this);
        QLocalServer::removeServer(ipcSocketPath());
        server_->listen(ipcSocketPath());
        connect(server_, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket *s = server_->nextPendingConnection()) {
                // Read straight away: the bytes are often already in the buffer
                // before readyRead can be connected, and a missed command looks
                // like the launcher doing nothing.
                auto apply = [this](const QByteArray &bytes) {
                    const QString cmd = QString::fromUtf8(bytes).trimmed();
                    if (cmd == "show") showWindow();
                    else if (cmd == "hide") hide();
                    else if (cmd == "toggle") toggleWindow();
                    else if (cmd == "quit") qApp->quit();
                };
                connect(s, &QLocalSocket::readyRead, s, [apply, s] { apply(s->readAll()); });
                if (s->waitForReadyRead(200))
                    apply(s->readAll());
                connect(s, &QLocalSocket::disconnected, s, &QLocalSocket::deleteLater);
            }
        });

        // ---- wiring ------------------------------------------------------------
        connect(startBtn_, &QPushButton::clicked, this, [this] { resumeOrStart(); });
        connect(pauseBtn_, &QPushButton::clicked, this, [this] { pause(); });
        connect(stopBtn_, &QPushButton::clicked, this, [this] { stop(); });
        connect(actStart_, &QAction::triggered, this, [this] { resumeOrStart(); });
        connect(actPause_, &QAction::triggered, this, [this] { pause(); });
        connect(actStop_, &QAction::triggered, this, [this] { stop(); });
        connect(actBuild_, &QAction::triggered, this, [this] { buildSelected(todayString()); });
        connect(buildBtn_, &QPushButton::clicked, this, [this] {
            buildSelected(dayCombo_->currentData().toString());
        });
        connect(actFrames_, &QAction::triggered, this, [this] { openPath(framesDir()); });
        connect(actVideos_, &QAction::triggered, this, [this] { openPath(videosDir()); });
        connect(openFrames, &QPushButton::clicked, this, [this] { openPath(framesDir()); });
        connect(openVideos, &QPushButton::clicked, this, [this] { openPath(videosDir()); });
        connect(actShow_, &QAction::triggered, this, [this] { showWindow(); });
        connect(actQuit_, &QAction::triggered, this, [this] { qApp->quit(); });
        new QShortcut(QKeySequence("Ctrl+Return"), this, [this] { resumeOrStart(); });
        new QShortcut(QKeySequence("Ctrl+P"), this, [this] { pause(); });
        new QShortcut(QKeySequence("Ctrl+S"), this, [this] { stop(); });
        connect(tray_, &QSystemTrayIcon::activated, this,
                [this](QSystemTrayIcon::ActivationReason r) {
                    if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
                        toggleWindow();
                });
        connect(framesList_, &QListWidget::itemDoubleClicked, this,
                [this](QListWidgetItem *it) {
                    if (it) openPath(it->data(Qt::UserRole).toString());
                });
        connect(videosList_, &QListWidget::itemDoubleClicked, this,
                [this](QListWidgetItem *it) {
                    if (it) openPath(it->data(Qt::UserRole).toString());
                });
        connect(intervalSpin_, &QSpinBox::valueChanged, this, [this](int v) {
            run(QString("daylapse config set interval %1").arg(v));
            if (state_ == State::Running || state_ == State::Paused) {
                run("systemctl --user restart " + kService);
                run("sleep 0.4");   // let it come back before the next poll
            }
            statusBar()->showMessage(QString("interval set to %1 s").arg(v), 4000);
            refresh();
        });

        refresh();
        timer_ = new QTimer(this);
        connect(timer_, &QTimer::timeout, this, [this] { refresh(); });
        timer_->start(3000);
    }

    bool trayAvailable() const { return QSystemTrayIcon::isSystemTrayAvailable(); }

    // Same code paths the buttons and tray menu call, reachable headlessly:
    //   daylapse-gui --action=start|pause|resume|stop
    int performAction(const QString &a)
    {
        if (a == "pause") { pause(); return 0; }
        if (a == "resume" || a == "start") { resumeOrStart(); return 0; }
        if (a == "stop") { stop(); return 0; }
        fprintf(stderr, "unknown action '%s' (start|pause|resume|stop)\n", qPrintable(a));
        return 2;
    }

protected:
    void closeEvent(QCloseEvent *e) override
    {
        if (tray_->isVisible()) {
            hide();
            e->ignore();
            if (!hinted_) {
                tray_->showMessage("daylapse", "Still running in the tray. Use the tray menu to pause or stop.",
                                   QSystemTrayIcon::Information, 4000);
                hinted_ = true;
            }
        } else {
            QMainWindow::closeEvent(e);
        }
    }

private:
    static QString todayString() { return QDate::currentDate().toString("yyyy-MM-dd"); }

    void showWindow()
    {
        show();
        raise();
        activateWindow();
    }

    void toggleWindow()
    {
        if (isVisible() && !isMinimized()) hide();
        else showWindow();
    }

    void openPath(const QString &path)
    {
        if (path.isEmpty()) return;
        if (!QFileInfo::exists(path)) {
            statusBar()->showMessage("missing: " + path, 5000);
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    }

    void resumeOrStart()
    {
        if (state_ == State::Paused) {
            run("systemctl --user kill --signal=CONT " + kService);
            statusBar()->showMessage("resumed", 3000);
        } else if (state_ != State::Running) {
            run("systemctl --user start " + kService);
            statusBar()->showMessage("capture started", 3000);
        }
        refresh();
    }

    void pause()
    {
        if (state_ == State::Running) {
            run("systemctl --user kill --signal=STOP " + kService);
            statusBar()->showMessage("paused", 3000);
        }
        refresh();
    }

    void stop()
    {
        run("systemctl --user stop " + kService);
        statusBar()->showMessage("capture stopped", 3000);
        refresh();
    }

    void buildSelected(const QString &day)
    {
        if (day.isEmpty()) {
            statusBar()->showMessage("pick a day first", 4000);
            return;
        }
        statusBar()->showMessage("building " + day + " …");
        QApplication::setOverrideCursor(Qt::BusyCursor);
        const QString out = run("daylapse build " + day + " 2>&1", 600000);
        QApplication::restoreOverrideCursor();
        statusBar()->showMessage(out.isEmpty() ? "build finished" : out.right(160), 8000);
        refresh();
    }

    void refresh()
    {
        const Snapshot s = readState();
        state_ = s.state;

        QString stateText, colour;
        switch (s.state) {
        case State::Running: stateText = "Capturing"; colour = "#e81123"; break;
        case State::Paused:  stateText = "Paused";    colour = "#f6ac28"; break;
        default:             stateText = "Stopped";   colour = QString();  break;
        }
        stateLabel_->setText(stateText);
        stateLabel_->setStyleSheet(colour.isEmpty() ? "" : "color: " + colour + ";");

        QStringList bits;
        bits << QString("%1 s interval").arg(intervalSpin_->value());
        bits << QString("%1 frames today").arg(s.framesToday);
        if (!s.newestAgo.isEmpty()) bits << s.newestAgo;
        bits << "grabber " + configValue("grabber", "auto");
        if (!s.serviceKnown) bits << "service unit missing";
        detailLabel_->setText(bits.join("  ·  "));

        startBtn_->setEnabled(s.state != State::Running);
        startBtn_->setText(s.state == State::Paused ? "Resume" : "Start");
        pauseBtn_->setEnabled(s.state == State::Running);
        stopBtn_->setEnabled(s.state != State::Stopped);
        actStart_->setEnabled(s.state != State::Running);
        actStart_->setText(s.state == State::Paused ? "Resume capture" : "Start capture");
        actPause_->setEnabled(s.state == State::Running);
        actStop_->setEnabled(s.state != State::Stopped);

        tray_->setIcon(stateIcon(s.state));
        setWindowIcon(stateIcon(s.state));
        setWindowTitle(QString("daylapse — %1").arg(stateText));
        const QString word = s.state == State::Running ? "capturing"
                             : s.state == State::Paused ? "paused" : "stopped";
        tray_->setToolTip(QString("daylapse — %1 · %2 s · %3 frames today")
                              .arg(word).arg(intervalSpin_->value()).arg(s.framesToday));
        actShow_->setText(isVisible() ? "Hide window" : "Show window");

        refreshFrames();
        refreshVideos();
    }

    void refreshFrames()
    {
        const QString day = todayString();
        QDir dir(framesDir() + "/" + day);
        const auto files = dir.entryInfoList({"*.jpg"}, QDir::Files, QDir::Name);
        framesTitle_->setText(QString("Frames today — %1 (%2)").arg(day).arg(files.size()));
        if (framesList_->count() == files.size())
            return;
        framesList_->clear();
        for (const auto &fi : files) {
            const QString n = fi.completeBaseName();      // 20261207-214600
            const QString time = n.section('-', 1, 1);
            const QString pretty = time.size() == 6
                                       ? time.left(2) + ":" + time.mid(2, 2) + ":" + time.right(2)
                                       : n;
            auto *item = new QListWidgetItem(pretty + QString("   %1 KB").arg(fi.size() / 1024));
            item->setData(Qt::UserRole, fi.absoluteFilePath());
            framesList_->addItem(item);
        }
        if (framesList_->count() > 0)
            framesList_->scrollToBottom();
    }

    void refreshVideos()
    {
        // Rebuild on a content signature. Comparing entry counts froze the labels:
        // today's frame directory stays at one entry while gaining a frame every
        // minute, so the day selector kept saying "1 frame" all afternoon.
        QDir dir(videosDir());
        const auto files = dir.entryInfoList({"daylapse-*.mp4"}, QDir::Files, QDir::Time);
        QString videoSig;
        for (const auto &fi : files)
            videoSig += fi.fileName() + ':' + QString::number(fi.size()) + ':'
                        + QString::number(fi.lastModified().toSecsSinceEpoch()) + ';';
        if (videoSig != videoSig_) {
            videoSig_ = videoSig;
            videosList_->clear();
            for (const auto &fi : files) {
                const QString day = fi.completeBaseName().mid(QString("daylapse-").size());
                auto *item = new QListWidgetItem(
                    QString("%1    %2 MB    %3")
                        .arg(day,
                             QString::number(fi.size() / 1048576.0, 'f', 1),
                             fi.lastModified().toString("HH:mm")));
                item->setData(Qt::UserRole, fi.absoluteFilePath());
                videosList_->addItem(item);
            }
        }

        // days that have frames, newest first
        QDir fdir(framesDir());
        const auto days = fdir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        QVector<int> counts(days.size());
        QString daySig;
        for (int i = 0; i < days.size(); ++i) {
            counts[i] = QDir(framesDir() + "/" + days.at(i))
                            .entryList({"*.jpg"}, QDir::Files).size();
            daySig += days.at(i) + ':' + QString::number(counts.at(i)) + ';';
        }
        if (daySig != daySig_) {
            daySig_ = daySig;
            const QString keep = dayCombo_->currentData().toString();
            dayCombo_->clear();
            for (int i = days.size() - 1; i >= 0; --i) {
                const int n = counts.at(i);
                dayCombo_->addItem(QString("%1  (%2 %3)")
                                       .arg(days.at(i))
                                       .arg(n)
                                       .arg(n == 1 ? "frame" : "frames"),
                                   days.at(i));
            }
            const int idx = dayCombo_->findData(keep);
            if (idx >= 0)
                dayCombo_->setCurrentIndex(idx);
        }
    }

    QLabel *stateLabel_ = nullptr;
    QLabel *detailLabel_ = nullptr;
    QLabel *framesTitle_ = nullptr;
    QLabel *framesPath_ = nullptr;
    QSpinBox *intervalSpin_ = nullptr;
    QPushButton *startBtn_ = nullptr;
    QPushButton *pauseBtn_ = nullptr;
    QPushButton *stopBtn_ = nullptr;
    QPushButton *buildBtn_ = nullptr;
    QListWidget *framesList_ = nullptr;
    QListWidget *videosList_ = nullptr;
    QComboBox *dayCombo_ = nullptr;
    QString videoSig_;
    QString daySig_;
    QSystemTrayIcon *tray_ = nullptr;
    QLocalServer *server_ = nullptr;
    QAction *actStart_ = nullptr;
    QAction *actPause_ = nullptr;
    QAction *actStop_ = nullptr;
    QAction *actBuild_ = nullptr;
    QAction *actFrames_ = nullptr;
    QAction *actVideos_ = nullptr;
    QAction *actShow_ = nullptr;
    QAction *actQuit_ = nullptr;
    QTimer *timer_ = nullptr;
    State state_ = State::Stopped;
    bool hinted_ = false;
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("daylapse");
    QApplication::setDesktopFileName("daylapse-gui");
    QApplication::setQuitOnLastWindowClosed(false);   // the tray keeps it alive

    // One tray icon only. A second launch hands its wish to the running instance
    // over a local socket: clicking the launcher must show the window, not exit
    // silently because a tray copy already exists.
    const bool headless = argc > 1 && QString::fromUtf8(argv[1]).startsWith("--action=");
    const bool dbg = qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG");
    auto trace = [dbg](const char *m) { if (dbg) fprintf(stderr, "daylapse-gui: %s\n", m); };
    if (!headless) {
        trace("connecting to running instance");
        QLocalSocket probe;
        probe.connectToServer(ipcSocketPath());
        trace("connect attempted");
        if (probe.waitForConnected(300)) {
            const bool askHide = argc > 1 && QString::fromUtf8(argv[1]) == "--hidden";
            trace(askHide ? "sending hide" : "sending show");
            probe.write(askHide ? "hide" : "show");
            probe.flush();
            probe.waitForBytesWritten(300);
            probe.abort();
            trace("handed over, exiting");
            return 0;
        }
        trace("no running instance");
    }

    // Icons in the hicolor theme give the launcher entry a name it can resolve
    // (Icon=daylapse) without hardcoding a path per machine.
    const QString iconDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                            + "/icons/hicolor/256x256/apps";
    QDir().mkpath(iconDir);
    stateIcon(State::Running, 256).pixmap(256, 256).save(iconDir + "/daylapse.png");

    MainWindow w;

    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromUtf8(argv[i]);
        if (a.startsWith("--action="))
            return w.performAction(a.mid(QString("--action=").size()));
    }

    if (argc > 1 && QString(argv[1]) == "--hidden")
        w.hide();
    else
        w.show();

    if (!w.trayAvailable())
        fprintf(stderr, "no system tray on this desktop; the window still works\n");

    return app.exec();
}
