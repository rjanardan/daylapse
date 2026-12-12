// daylapse-gui — control panel for the daylapse screen capture loop.
// Native Qt6 Widgets app, no Q_OBJECT/moc: all wiring uses lambdas.
//
//   build: g++ -O2 -fPIC -std=c++20 daylapse-gui.cpp \
//            $(pkg-config --cflags --libs Qt6Widgets Qt6Network) -o daylapse-gui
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
#include <QContextMenuEvent>
#include <QSet>
#include <algorithm>
#include <QMenu>
#include <QLocalServer>
#include <QScrollArea>
#include <QScrollBar>
#include <QLocalSocket>
#include <QThread>
#include <QImage>
#include <QMouseEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QShortcut>
#include <QPlainTextEdit>
#include <QDialogButtonBox>
#include <QHash>
#include <algorithm>
#include <functional>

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

QString configFile() { return homePath() + "/.config/daylapse/config"; }

QString configValue(const QString &key, const QString &fallback);

// Directories come from the same settings file the CLI reads, so `dir` and
// `out` move both halves together. The fallback matches the CLI default.
QString framesDir()
{
    const QString configured = configValue("dir", QString());
    return configured.isEmpty() ? homePath() + "/Videos/daylapse/frames" : configured;
}

QString videosDir()
{
    const QString configured = configValue("out", QString());
    return configured.isEmpty() ? homePath() + "/Videos/daylapse" : configured;
}

QString dataDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/daylapse";
}

// Pause and resume events are written here so the timeline can tell a deliberate
// pause apart from an idle gap. Only this panel writes them; a pause issued with
// systemctl from a shell shows up as a plain gap.
QString eventsLog() { return dataDir() + "/events.log"; }

// The folder the icon opens is the archive root: frames, collages and notes are
// all one level below it, and that is the place a person means by "the folder".
// One rule for every dropdown in this app: the label needs air on the left, and under Breeze
// a combo ignores padding-left for its label box, so the inset has to live in the item text.
// Adding a combo? Use addComboItem(), never addItem(), or it will press the border.
static void addComboItem(QComboBox *combo, const QString &label, const QVariant &data = {})
{
    if (!label.startsWith(QLatin1String("  ")))
        combo->addItem(QStringLiteral("  ") + label, data);
    else
        combo->addItem(label, data);
}

QString mediaRoot()
{
    return QFileInfo(framesDir()).dir().path();
}

// Markdown pages and their image copies. Configurable because a vault user wants
// them inside the vault while everyone else wants them next to the screens.
QString notesDir()
{
    const QString configured = configValue("notes_dir", QString());
    if (!configured.isEmpty())
        return QDir::cleanPath(configured);
    return mediaRoot() + "/notes";
}

void setConfigValue(const QString &key, const QString &value)
{
    QDir().mkpath(QFileInfo(configFile()).dir().path());
    QStringList lines;
    {
        QFile in(configFile());
        if (in.open(QIODevice::ReadOnly | QIODevice::Text))
            lines = QString::fromUtf8(in.readAll()).split('\n');
    }
    bool replaced = false;
    for (QString &line : lines) {
        if (line.startsWith(key + "=")) {
            line = key + "=" + value;
            replaced = true;
        }
    }
    if (!replaced)
        lines.insert(lines.size() - (lines.last().isEmpty() ? 1 : 0), key + "=" + value);
    // QSaveFile, not write-then-rename: QFile::rename refuses to overwrite an existing
    // file, so every settings change after the first silently did nothing.
    QSaveFile out(configFile());
    out.setDirectWriteFallback(true);
    if (out.open(QIODevice::WriteOnly | QIODevice::Text)) {
        out.write(lines.join('\n').toUtf8());
        out.commit();
    }
}

// Collages live beside the frames, one PNG per day.
QString collagesDir()
{
    return QFileInfo(framesDir()).dir().path() + "/collages";
}

void logEvent(const QString &what)
{
    QDir().mkpath(dataDir());
    QFile f(eventsLog());
    if (f.open(QIODevice::Append | QIODevice::Text))
        f.write(QString("%1 %2\n")
                    .arg(QDateTime::currentSecsSinceEpoch())
                    .arg(what)
                    .toUtf8());
}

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

// The frames column can be dragged between these; the value is remembered in
// gui.ini because it is a layout preference, not a capture setting.
// One idiom for the small controls: a hairline border is the cheapest cue that
// something is pressable.
QString cueStyle()
{
    return QStringLiteral(
        "QPushButton {"
        "  border: 1px solid palette(mid);"
        "  border-radius: 4px;"
        "  padding: 0px 8px;"
        "  background: palette(button);"
        "}"
        "QPushButton:hover { border-color: palette(highlight); }"
        "QPushButton:pressed { background: palette(midlight); }"
        "QPushButton:focus { border-color: palette(highlight); }");
}

constexpr int kFramesMin = 320;
constexpr int kFramesMax = 760;
constexpr int kFramesDefault = 470;

QSettings guiPrefs()
{
    return QSettings(QSettings::IniFormat, QSettings::UserScope, "daylapse", "gui");
}

int framesWidthPref()
{
    QSettings p = guiPrefs();
    return qBound(kFramesMin, p.value("framesWidth", kFramesDefault).toInt(), kFramesMax);
}

void storeFramesWidth(int w)
{
    QSettings p = guiPrefs();
    p.setValue("framesWidth", qBound(kFramesMin, w, kFramesMax));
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

// ---------------------------------------------------------------- day model --

struct DayData {
    QVector<qint64> stamps;                        // epoch seconds of each frame
    QVector<QString> names;                        // file names, same order
    QVector<QPair<qint64, qint64>> paused;         // merged pause spans
    QString day;                                   // yyyy-MM-dd
};

DayData loadDay(const QString &dayPath)
{
    DayData d;
    d.day = QFileInfo(dayPath).fileName();
    QFile idx(dayPath + "/index.tsv");
    if (idx.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!idx.atEnd()) {
            const QString line = QString::fromUtf8(idx.readLine()).trimmed();
            if (line.isEmpty()) continue;
            const QStringList parts = line.split('\t');
            if (parts.size() < 2) continue;
            bool ok = false;
            const qint64 t = parts.at(0).toLongLong(&ok);
            if (ok) { d.stamps.append(t); d.names.append(parts.at(1)); }
        }
    }
    // index.tsv is not written by older versions / hand-built days: fall back to
    // file names, which carry the capture time.
    if (d.stamps.isEmpty()) {
        const QDate date = QDate::fromString(d.day, "yyyy-MM-dd");
        QDir dir(dayPath);
        const auto files = dir.entryInfoList({"*.jpg"}, QDir::Files, QDir::Name);
        for (const auto &fi : files) {
            const QString t = fi.completeBaseName().section('-', 1, 1);
            const QTime tm = QTime::fromString(t, "HHmmss");
            if (date.isValid() && tm.isValid()) {
                d.stamps.append(QDateTime(date, tm).toSecsSinceEpoch());
                d.names.append(fi.fileName());
            }
        }
    }

    if (d.stamps.isEmpty())
        return d;

    const qint64 dayStart = QDateTime(QDate::fromString(d.day, "yyyy-MM-dd"), QTime(0, 0))
                                .toSecsSinceEpoch();
    const qint64 dayEnd = dayStart + 86400;

    QVector<QPair<qint64, qint64>> raw;
    QFile ev(eventsLog());
    if (ev.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qint64 pausedAt = -1;
        while (!ev.atEnd()) {
            const QString line = QString::fromUtf8(ev.readLine()).trimmed();
            const QStringList p = line.split(' ');
            if (p.size() < 2) continue;
            const qint64 t = p.at(0).toLongLong();
            if (p.at(1) == "pause") {
                pausedAt = t;
            } else if (p.at(1) == "resume" && pausedAt > 0 && t > pausedAt) {
                raw.append({pausedAt, t});
                pausedAt = -1;
            }
        }
        if (pausedAt > 0)
            raw.append({pausedAt, qMin<qint64>(dayEnd, QDateTime::currentSecsSinceEpoch())});
    }
    for (auto span : raw) {
        const qint64 a = qMax(span.first, dayStart);
        const qint64 b = qMin(span.second, dayEnd);
        if (b > a)
            d.paused.append({a, b});
    }
    std::sort(d.paused.begin(), d.paused.end());
    return d;
}

// ----------------------------------------------------------------- preview ---

class FramePreview : public QWidget
{
public:
    explicit FramePreview(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMinimumSize(320, 220);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setToolTip("Arrow keys move through frames, double-click opens the file");
        setCursor(Qt::ArrowCursor);
    }

    void setFrame(const QString &path, const QString &caption)
    {
        if (path == path_) {
            caption_ = caption;
            update();
            return;
        }
        path_ = path;
        image_ = QImage(path);
        caption_ = caption;
        update();
    }

    void clear(const QString &placeholder = "Select a frame")
    {
        path_.clear();
        image_ = QImage();
        caption_ = placeholder;
        update();
    }

    std::function<void()> onOpen;
    std::function<void()> onCropChanged;
    bool hasFrame() const { return !image_.isNull(); }
    QString path() const { return path_; }

    // ---- crop ---------------------------------------------------------------
    // The selection is kept in widget coordinates and translated to image pixels only
    // when it is used, so zooming or resizing after drawing it cannot skew the crop.
    void setCropMode(bool on)
    {
        cropMode_ = on;
        sel_ = QRect();          // a default one is laid out on the next paint
        setCursor(on ? Qt::CrossCursor : (zoom_ > 1.0 ? Qt::OpenHandCursor : Qt::ArrowCursor));
        setFocusPolicy(on ? Qt::StrongFocus : Qt::NoFocus);
        if (on)
            setFocus();
        update();
        if (onCropChanged)
            onCropChanged();
    }
    bool cropMode() const { return cropMode_; }

    void setSelectionRect(const QRect &widgetRect)
    {
        sel_ = widgetRect.normalized();
        update();
        if (onCropChanged)
            onCropChanged();
    }
    QRect selection() const { return sel_; }

    // The selection in image pixels, or a null rect when there is nothing worth saving.
    QRect selectionInImage() const
    {
        if (sel_.isNull() || want_.isEmpty() || image_.isNull())
            return QRect();
        const double sx = double(image_.width()) / want_.width();
        const double sy = double(image_.height()) / want_.height();
        QRect r(int((sel_.x() - at_.x()) * sx), int((sel_.y() - at_.y()) * sy),
                int(sel_.width() * sx), int(sel_.height() * sy));
        return r.intersected(QRect(QPoint(0, 0), image_.size()));
    }

    // Re-read the file from disk after an overwrite: the path did not change, the
    // pixels did.
    void reload()
    {
        if (path_.isEmpty())
            return;
        image_ = QImage(path_);
        update();
    }

    // 1.0 is "fit the pane"; below that the frame is drawn smaller than the pane,
    // above it the image is clipped and drag pans around it.
    void setZoom(double z)
    {
        zoom_ = qBound(0.5, z, 4.0);
        if (zoom_ <= 1.0)
            pan_ = QPoint();
        setCursor(zoom_ > 1.0 ? Qt::OpenHandCursor : Qt::ArrowCursor);
        update();
    }
    double zoom() const { return zoom_; }

    // Debug-only: post the press, move and release a drag would deliver, so the pan
    // path can be exercised where synthetic pointer input is discarded.
    // Debug-only: post the press, move and release a handle drag would deliver, for
    // verification where synthetic pointer input is discarded.
    void probeCropDrag(const QPoint &from, const QPoint &to)
    {
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(from), QPointF(from),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(to), QPointF(to),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &move);
        QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(to), QPointF(to),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &rel);
        repaint();
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
            const QRect r = selectionInImage();
            fprintf(stderr, "crop drag %d,%d -> %d,%d : selection %dx%d px\n",
                    from.x(), from.y(), to.x(), to.y(), r.width(), r.height());
        }
    }

    void probeDrag(int dx, int dy)
    {
        if (zoom_ <= 1.0)
            zoom_ = 1.25;
        const QPoint c(width() / 2, height() / 2);
        const QPoint m = c - QPoint(dx, dy);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(c), QPointF(c),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &press);
        QMouseEvent move(QEvent::MouseMove, QPointF(m), QPointF(m),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &move);
        QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(m), QPointF(m),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(this, &rel);
        repaint();      // paint clamps pan_, so read it after one
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "preview pan: %d,%d at zoom %.2f (size %dx%d)\n",
                    pan_.x(), pan_.y(), zoom_, width(), height());
    }

protected:
    enum class Zone { None, New, Move, TopLeft, Top, TopRight, Right, BottomRight,
                      Bottom, BottomLeft, Left };

    QRect centralRect() const
    {
        const QRect shown(at_, want_);
        const QRect area = rect().adjusted(0, 0, 0, -22);
        return shown.intersected(area.isValid() ? area : rect());
    }

    std::array<QRect, 8> handles() const
    {
        const int h = 9;
        const int half = h / 2;
        const QRect r = sel_;
        auto box = [&](int x, int y) { return QRect(x - half, y - half, h, h); };
        return {box(r.left(), r.top()),        box(r.center().x(), r.top()),
                box(r.right(), r.top()),       box(r.right(), r.center().y()),
                box(r.right(), r.bottom()),    box(r.center().x(), r.bottom()),
                box(r.left(), r.bottom()),     box(r.left(), r.center().y())};
    }

    Zone zoneAt(const QPoint &pt) const
    {
        if (sel_.isNull())
            return Zone::New;
        const std::array<QRect, 8> hs = handles();
        const Zone zones[8] = {Zone::TopLeft, Zone::Top, Zone::TopRight, Zone::Right,
                               Zone::BottomRight, Zone::Bottom, Zone::BottomLeft, Zone::Left};
        for (int i = 0; i < 8; ++i)
            if (hs[i].adjusted(-2, -2, 2, 2).contains(pt))
                return zones[i];
        if (sel_.contains(pt))
            return Zone::Move;
        return Zone::New;
    }

    void applyZoneCursor(Zone z)
    {
        switch (z) {
        case Zone::TopLeft:
        case Zone::BottomRight: setCursor(Qt::SizeFDiagCursor); break;
        case Zone::TopRight:
        case Zone::BottomLeft: setCursor(Qt::SizeBDiagCursor); break;
        case Zone::Top:
        case Zone::Bottom: setCursor(Qt::SizeVerCursor); break;
        case Zone::Left:
        case Zone::Right: setCursor(Qt::SizeHorCursor); break;
        case Zone::Move: setCursor(Qt::SizeAllCursor); break;
        case Zone::New: setCursor(Qt::CrossCursor); break;
        case Zone::None: break;
        }
    }

    void dragSelection(const QPoint &pt)
    {
        const QRect bounds = centralRect();
        if (zone_ == Zone::Move) {
            // A move translates. Clamping its edges afterwards would shrink the crop
            // whenever it reached the picture's edge, which reads as a resize the person
            // never asked for.
            QRect r = selStart_;
            const QPoint delta = pt - pressAt_;
            const int dx = qBound(bounds.left() - r.left(), delta.x(), bounds.right() - r.right());
            const int dy = qBound(bounds.top() - r.top(), delta.y(), bounds.bottom() - r.bottom());
            r.translate(dx, dy);
            sel_ = r;
            update();
            if (onCropChanged)
                onCropChanged();
            return;
        }

        QRect r = selStart_;
        switch (zone_) {
        case Zone::TopLeft: r.setTopLeft(pt); break;
        case Zone::Top: r.setTop(pt.y()); break;
        case Zone::TopRight: r.setTopRight(pt); break;
        case Zone::Right: r.setRight(pt.x()); break;
        case Zone::BottomRight: r.setBottomRight(pt); break;
        case Zone::Bottom: r.setBottom(pt.y()); break;
        case Zone::BottomLeft: r.setBottomLeft(pt); break;
        case Zone::Left: r.setLeft(pt.x()); break;
        default: r = QRect(pressAt_, pt); break;      // Zone::New
        }
        r = r.normalized().intersected(bounds);
        if (r.width() < 8 || r.height() < 8)
            return;
        sel_ = r;
        update();
        if (onCropChanged)
            onCropChanged();
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (cropMode_ && e->button() == Qt::LeftButton) {
            zone_ = zoneAt(e->pos());
            pressAt_ = e->pos();
            selStart_ = sel_;
            if (zone_ == Zone::New) {
                selStart_ = QRect(e->pos(), QSize());
                sel_ = selStart_;
            }
            update();
            return;
        }
        if (e->button() == Qt::LeftButton && zoom_ > 1.0) {
            dragging_ = true;
            dragFrom_ = e->pos();
            panAtDrag_ = pan_;
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        QWidget::mousePressEvent(e);
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (cropMode_ && (e->buttons() & Qt::LeftButton)) {
            if (zone_ == Zone::None)          // hovering, no drag yet
                applyZoneCursor(zoneAt(e->pos()));
            else
                dragSelection(e->pos());
            return;
        }
        if (cropMode_) {
            applyZoneCursor(zoneAt(e->pos()));
            return;
        }
        if (!dragging_) {
            QWidget::mouseMoveEvent(e);
            return;
        }
        pan_ = panAtDrag_ - (e->pos() - dragFrom_);
        update();
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (cropMode_ && e->button() == Qt::LeftButton) {
            if (sel_.width() < 8 || sel_.height() < 8) {
                // A click outside the rectangle starts over from the default one rather
                // than leaving the crop empty.
                const QRect bounds = centralRect();
                const int mx = qMax(8, bounds.width() / 25);
                const int my = qMax(8, bounds.height() / 25);
                sel_ = bounds.adjusted(mx, my, -mx, -my);
            }
            zone_ = Zone::None;
            update();
            if (onCropChanged)
                onCropChanged();
            return;
        }
        if (dragging_ && e->button() == Qt::LeftButton) {
            dragging_ = false;
            setCursor(Qt::OpenHandCursor);
            return;
        }
        QWidget::mouseReleaseEvent(e);
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (cropMode_ && e->key() == Qt::Key_Escape) {
            sel_ = QRect();
            update();
            if (onCropChanged)
                onCropChanged();
            return;
        }
        QWidget::keyPressEvent(e);
    }

    void wheelEvent(QWheelEvent *e) override
    {
        if (!(e->modifiers() & Qt::ControlModifier)) {
            QWidget::wheelEvent(e);
            return;
        }
        setZoom(zoom_ * (e->angleDelta().y() > 0 ? 1.25 : 1.0 / 1.25));
        e->accept();
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), palette().color(QPalette::Base));

        const int captionH = 22;
        QRect area = rect().adjusted(0, 0, 0, -captionH);

        if (image_.isNull()) {
            p.setPen(palette().color(QPalette::Mid));
            p.drawText(rect(), Qt::AlignCenter, caption_);
            return;
        }
        const QSize fit = image_.size().scaled(area.size(), Qt::KeepAspectRatio);
        const QSize want(qMax(1, int(fit.width() * zoom_)), qMax(1, int(fit.height() * zoom_)));
        const QImage shown = image_.scaled(want, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QPoint at;
        if (want.width() <= area.width() && want.height() <= area.height()) {
            at = QPoint(area.x() + (area.width() - want.width()) / 2,
                        area.y() + (area.height() - want.height()) / 2);
            pan_ = QPoint();
        } else {
            const int maxX = qMax(0, want.width() - area.width());
            const int maxY = qMax(0, want.height() - area.height());
            pan_.setX(qBound(0, pan_.x(), maxX));
            pan_.setY(qBound(0, pan_.y(), maxY));
            at = QPoint(area.x() - pan_.x(), area.y() - pan_.y());
        }
        at_ = at;
        want_ = want;
        p.setClipRect(area);
        p.drawImage(at, shown);
        p.setClipping(false);

        if (cropMode_ && sel_.isNull() && !want_.isEmpty()) {
            // Open with a rectangle already on the frame: the usual crop is "most of it",
            // and dragging an edge is cheaper than drawing from nothing.
            const QRect shown(at_, want_);
            const int mx = qMax(8, shown.width() / 25);
            const int my = qMax(8, shown.height() / 25);
            sel_ = shown.adjusted(mx, my, -mx, -my).intersected(area);
            if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                fprintf(stderr, "crop default: at=%d,%d want=%dx%d sel=%d,%d %dx%d\n",
                        at_.x(), at_.y(), want_.width(), want_.height(),
                        sel_.x(), sel_.y(), sel_.width(), sel_.height());
            if (onCropChanged)
                onCropChanged();
        }
        if (cropMode_ && !sel_.isNull()) {
            // Dim what will be dropped, then outline what stays: two lines so the
            // selection reads on a white slide and on a dark one.
            QPainterPath outside;
            outside.addRect(area);
            QPainterPath hole;
            hole.addRect(sel_.intersected(area));
            p.fillPath(outside.subtracted(hole), QColor(0, 0, 0, 90));
            p.setPen(QPen(Qt::black, 1, Qt::DashLine));
            p.drawRect(sel_.adjusted(-1, -1, 1, 1));
            p.setPen(QPen(Qt::white, 1));
            p.drawRect(sel_);
            // Eight handles: four corners and four edge midpoints. The whole set is drawn
            // every time so the target never has to be guessed.
            p.setPen(QPen(Qt::black, 1));
            p.setBrush(Qt::white);
            for (const QRect &h : handles()) {
                p.drawRect(h);
                p.setBrush(Qt::white);
            }
            p.setBrush(Qt::NoBrush);
        }

        p.setPen(palette().color(QPalette::WindowText));
        // A day summary can be a paragraph; the caption stays one line and elides.
        const QRect cap(6, height() - captionH, width() - 12, captionH);
        QString text = caption_;
        if (!qFuzzyCompare(zoom_, 1.0))
            text += QString(QString::fromUtf8("  ·  %1%")).arg(int(qRound(zoom_ * 100)));
        p.drawText(cap, Qt::AlignCenter,
                   QFontMetrics(font()).elidedText(text, Qt::ElideRight, cap.width()));
    }

    void mouseDoubleClickEvent(QMouseEvent *) override
    {
        if (onOpen && !path_.isEmpty())
            onOpen();
    }

    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        update();
    }

private:
    QImage image_;
    QString path_;
    QString caption_ = "Select a frame";
    double zoom_ = 1.0;
    QPoint pan_;
    QPoint panAtDrag_;
    QPoint dragFrom_;
    bool dragging_ = false;
    bool cropMode_ = false;
    QRect sel_;
    QRect selStart_;
    QPoint pressAt_;
    Zone zone_ = Zone::None;
    QPoint cropFrom_;
    QPoint at_;      // where the drawn frame starts, in widget coordinates
    QSize want_;     // the size it is drawn at
};

// ---------------------------------------------------------------- timeline ---

// "06:00 - 06:30 testing slot" -> (360, 390, "testing slot"). People type the
// range into the box out of habit; honour it instead of making a second field.
static bool parseSlotRange(const QString &text, int *startMin, int *endMin, QString *label)
{
    static const QRegularExpression re(
        R"(^\s*(\d{1,2})[:.](\d{2})\s*(?:-|–|to)\s*(\d{1,2})[:.](\d{2})\s+(.+)$)");
    const auto m = re.match(text);
    if (!m.hasMatch())
        return false;
    *startMin = m.captured(1).toInt() * 60 + m.captured(2).toInt();
    int e = m.captured(3).toInt() * 60 + m.captured(4).toInt();
    if (e <= *startMin)
        e = *startMin + 30;                 // 06:00-06:00 is a half hour, not a day
    *endMin = e;
    *label = m.captured(5).trimmed();
    return true;
}

struct SlotItem {
    int id = -1;
    qint64 start = 0;
    qint64 end = 0;          // exclusive
    QString text;
    QString state = "planned";     // planned | done | missed
};

struct RibbonDay {
    QString day;                                   // yyyy-MM-dd
    qint64 start = 0;                              // local midnight, epoch seconds
    QVector<qint64> stamps;                        // frame epochs
    QVector<QPair<qint64, qint64>> paused;         // merged pause spans
    QVector<SlotItem> plans;                       // planner entries, sorted by start
};

constexpr int kCapH = 14;      // capture ribbon
constexpr int kPlanH = 30;     // planner ribbon, 30-minute cells
constexpr int kRulerH = 16;
constexpr int kGap = 4;
constexpr int kPadTop = 4;
constexpr int kRibbonH = kPadTop + kCapH + kGap + kPlanH + kGap + kRulerH + 4;
constexpr int kSlotSecs = 1800;

// The day labels above a scrolling canvas cannot scroll with it or they leave the
// screen, so they are painted by this thin widget, offset by the scroll position.
class DayStripHeader : public QWidget
{
public:
    explicit DayStripHeader(QWidget *parent = nullptr) : QWidget(parent)
    {
        setFixedHeight(20);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void setData(const QVector<RibbonDay> &days, int pxPerHour, const QString &today)
    {
        days_ = days;
        pxh_ = qMax(8, pxPerHour);
        today_ = today;
        update();
    }

    void setOffset(int px)
    {
        if (px == offset_)
            return;
        offset_ = px;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const QColor text = palette().color(QPalette::WindowText);
        const qint64 dayW = 24LL * pxh_;
        for (int i = 0; i < days_.size(); ++i) {
            const qint64 x = i * dayW - offset_;
            if (x > width() || x + dayW < 0)
                continue;
            // Pin the label to the left edge while its day is on screen: the label
            // sits at the day's start, which is usually scrolled off to the left.
            const qint64 labelX = qMax<qint64>(x, 0) + 6;
            const qint64 avail = qMin<qint64>(x + dayW, width()) - labelX - 6;
            if (avail < 24)
                continue;
            const QString name = days_[i].day;
            QFont f = font();
            f.setBold(name == today_);
            p.setFont(f);
            p.setPen(name == today_ ? text : QColor(text.red(), text.green(), text.blue(), 150));
            p.drawText(QRectF(labelX, 0, avail, height()),
                       Qt::AlignVCenter | Qt::AlignLeft, name);
            if (x >= 0) {
                p.setPen(QPen(QColor(text.red(), text.green(), text.blue(), 40), 1));
                p.drawLine(QPointF(x, 4), QPointF(x, height() - 4));
            }
        }
    }

private:
    QVector<RibbonDay> days_;
    int pxh_ = 60;
    int offset_ = 0;
    QString today_;
    QString focusDay_;
};

// One canvas, two lanes, many days: the read-only capture ribbon on top and the
// editable planner ribbon under it, sharing a single time axis so a plan and the
// screen it produced always line up.
class Ribbon : public QWidget
{
public:
    explicit Ribbon(QWidget *parent = nullptr) : QWidget(parent)
    {
        // A block is something you can inspect, so the pointer becomes an "i".
        // Qt has no info cursor; the theme's information icon is the honest source.
        const QIcon info = QIcon::fromTheme("dialog-information");
        if (!info.isNull()) {
            infoCursor_ = QCursor(info.pixmap(16, 16), 1, 1);
            haveInfoCursor_ = true;
        }
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "info cursor: %s\n", haveInfoCursor_ ? "from theme" : "fallback to arrow");
        setMouseTracking(true);
        setFixedHeight(kRibbonH);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
        // Arrows move the selected block, so the canvas must be able to hold focus.
        setFocusPolicy(Qt::StrongFocus);
    }

    std::function<void(qint64)> onSeek;                              // capture lane, ruler
    std::function<void(const QString &, qint64, qint64)> onSlotClick; // day, start, end
    std::function<void(int)> onSlotOpen;                             // planner block id
    std::function<void(int, const QString &)> onSlotState;           // id, planned|done|missed
    std::function<void(int, int)> onSlotShift;                       // id, minutes
    std::function<void(int)> onSlotDelete;
    QString focusDay_;      // the day the panel has open: its 00 is labelled
    qint64 playhead_ = 0;   // frame being played back, 0 = none
    bool playing_ = false;
    int playDir_ = 1;

public:
    void setPlayhead(qint64 t, bool playing, int dir = 1)
    {
        playhead_ = t;
        playing_ = playing;
        playDir_ = dir;
        update();
    }
    std::function<void(const QString &, qint64, qint64)> onSlotNew;
    std::function<void(qint64, qint64)> onHover;                     // cell start/end, 0 when none
    std::function<void(int)> onScrollBy;                             // pixels
    std::function<void(int)> onZoom;                                 // +1 / -1

    int pxPerHour() const { return pxh_; }
    int planTop() const { return kPadTop + kCapH + kGap; }
    int xForEpoch(qint64 t) const { return xFor(t); }
    qint64 snapAt(int x) const { return snapped(x); }

    void setData(const QVector<RibbonDay> &days, int pxPerHour, const QString &focusDay = QString())
    {
        days_ = days;
        pxh_ = qMax(8, pxPerHour);
        focusDay_ = focusDay;
        setFixedWidth(int(days_.size() * 24LL * pxh_));
        if (selectedSlot_ >= 0) {
            bool found = false;
            for (const RibbonDay &d : days_)
                for (const SlotItem &sl : d.plans)
                    if (sl.id == selectedSlot_)
                        found = true;
            if (!found)
                selectedSlot_ = -1;
        }
        update();
    }

    int selectedSlot() const { return selectedSlot_; }
    void selectSlot(int id)
    {
        selectedSlot_ = id;
        setFocus(Qt::OtherFocusReason);
        update();
    }

    void setSelected(qint64 t)
    {
        selected_ = t;
        update();
    }

    qint64 epochAt(int x) const
    {
        if (days_.isEmpty())
            return 0;
        const qint64 dayW = 24LL * pxh_;
        return days_.first().start + qint64(x) * 3600 / pxh_;
    }

    int xFor(qint64 t) const
    {
        if (days_.isEmpty())
            return 0;
        return int((t - days_.first().start) * pxh_ / 3600);
    }

protected:
    void paintEvent(QPaintEvent *ev) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor text = palette().color(QPalette::WindowText);
        const QColor base = palette().color(QPalette::Base);
        const QColor accent(64, 132, 214);
        const QColor amber(246, 172, 40);
        const QColor green(88, 140, 104);
        const qint64 dayW = 24LL * pxh_;
        const int capY = kPadTop;
        const int planY = kPadTop + kCapH + kGap;
        const int rulerY = planY + kPlanH + kGap;

        QFont small = font();
        small.setPointSizeF(qMax(6.5, font().pointSizeF() * 0.78));
        QFont tiny = font();
        tiny.setPointSizeF(qMax(6.0, font().pointSizeF() * 0.7));

        for (int i = 0; i < days_.size(); ++i) {
            const RibbonDay &d = days_.at(i);
            const qint64 x0 = i * dayW - ev->rect().x();   // relative to the paint origin
            const qint64 dx = i * dayW;
            if (dx > ev->rect().right() || dx + dayW < ev->rect().left())
                continue;
            Q_UNUSED(x0);

            // lanes
            p.setPen(Qt::NoPen);
            p.setBrush(base);
            p.drawRect(QRectF(dx, capY, dayW, kCapH));
            p.drawRect(QRectF(dx, planY, dayW, kPlanH));

            // capture: merge frames into runs so a busy hour reads as one band
            p.setBrush(accent);
            qint64 runStart = -1, runEnd = -1;
            auto flush = [&]() {
                if (runStart >= 0) {
                    const qint64 a = dx + (runStart - d.start) * pxh_ / 3600;
                    const qint64 b = dx + (runEnd - d.start) * pxh_ / 3600;
                    p.drawRect(QRectF(a, capY, qMax<qint64>(2, b - a), kCapH));
                }
                runStart = runEnd = -1;
            };
            for (qint64 t : d.stamps) {
                if (runStart < 0) { runStart = t; runEnd = t + 60; }
                else if (t - runEnd <= 120) { runEnd = t + 60; }
                else { flush(); runStart = t; runEnd = t + 60; }
            }
            flush();

            // pauses sit on top of the capture lane
            p.setBrush(amber);
            for (const auto &pr : d.paused) {
                const qint64 a = dx + (pr.first - d.start) * pxh_ / 3600;
                const qint64 b = dx + (pr.second - d.start) * pxh_ / 3600;
                p.drawRect(QRectF(a, capY, qMax<qint64>(2, b - a), kCapH));
            }

            // planner grid: a faint line every 30 minutes, a stronger one hourly
            const qint64 cell = dayW / 48;
            const QColor faint(text.red(), text.green(), text.blue(), 22);
            const QColor strong(text.red(), text.green(), text.blue(), 46);
            for (int s = 0; s <= 48; ++s) {
                p.setPen(QPen(s % 2 ? faint : strong, 1));
                const qint64 gx = dx + s * cell;
                p.drawLine(QPointF(gx, planY), QPointF(gx, planY + kPlanH));
            }
            p.setPen(QPen(strong, 1));
            p.drawLine(QPointF(dx, planY + kPlanH), QPointF(dx + dayW, planY + kPlanH));

            // planner blocks
            p.setFont(small);
            for (const SlotItem &s : d.plans) {
                const qint64 a = dx + (s.start - d.start) * pxh_ / 3600;
                const qint64 b = dx + (s.end - d.start) * pxh_ / 3600;
                const QRectF box(a + 1, planY + 2, qMax<qint64>(4, b - a - 2), kPlanH - 4);
                // Three states, three looks: what is still ahead is an outline,
                // what happened is solid green, what was missed is solid muted red.
                QColor fill, ink;
                if (s.state == "done") {
                    fill = green;
                    ink = QColor(Qt::white);
                } else if (s.state == "missed") {
                    fill = QColor(150, 84, 84);
                    ink = QColor(Qt::white);
                } else {
                    fill = QColor(green.red(), green.green(), green.blue(), 40);
                    ink = green;
                }
                if (s.state == "planned") {
                    p.setPen(QPen(green, 1, Qt::DashLine));
                    p.setBrush(fill);
                } else {
                    p.setPen(Qt::NoPen);
                    p.setBrush(fill);
                }
                p.drawRoundedRect(box, 3, 3);
                if (s.id == selectedSlot_) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(palette().color(QPalette::Highlight), 2));
                    p.drawRoundedRect(box.adjusted(-1, -1, 1, 1), 4, 4);
                }
                p.setPen(ink);
                const QString mark = s.state == "done" ? QString::fromUtf8("\u2713 ")
                                     : s.state == "missed" ? QString::fromUtf8("\u2715 ")
                                                           : QString();
                const QString label = QFontMetrics(small).elidedText(
                    mark + s.text, Qt::ElideRight, int(box.width()) - 8);
                p.drawText(box.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, label);
            }

            // hour ruler: every two hours at a normal zoom, every hour when zoomed in
            p.setFont(tiny);
            p.setPen(QColor(text.red(), text.green(), text.blue(), 170));
            const int stepH = pxh_ >= 100 ? 2 : 4;
            // The viewed day keeps its 00 at the start, because a fitted day begins
            // there with a little of the previous evening to its left. Other days
            // start on the edge their predecessor already labels 24.
            const bool showStart = (i == 0 || d.day == focusDay_);
            for (int h = (showStart ? 0 : stepH); h < 24; h += stepH) {
                const qint64 hx = dx + qint64(h) * pxh_;
                p.drawLine(QPointF(hx, rulerY), QPointF(hx, rulerY + 4));
                p.drawText(QRectF(hx + 2, rulerY + 3, qint64(pxh_) * stepH - 4, 12),
                           Qt::AlignLeft | Qt::AlignVCenter,
                           QString("%1").arg(h, 2, 10, QChar('0')));
            }
            // The day's own end, right-aligned, so the fitted view ends on a readable
            // 24 rather than a clipped label for the next day's 00. The boundary just
            // before the viewed day is skipped: its neighbour draws a 00 there.
            const bool nextIsFocus = (i + 1 < days_.size() && days_.at(i + 1).day == focusDay_);
            if (!nextIsFocus) {
                const qint64 hx = dx + 24LL * pxh_;
                p.drawLine(QPointF(hx, rulerY), QPointF(hx, rulerY + 4));
                const int tw = QFontMetrics(tiny).horizontalAdvance(QStringLiteral("24")) + 2;
                p.drawText(QRectF(hx - tw - 2, rulerY + 3, tw, 12),
                           Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("24"));
            }

            // day edge
            p.setPen(QPen(QColor(text.red(), text.green(), text.blue(), 70), 1));
            p.drawLine(QPointF(dx + dayW - 1, capY), QPointF(dx + dayW - 1, rulerY + 12));
        }

        // now marker and selection
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        if (!days_.isEmpty() && now >= days_.first().start
            && now < days_.last().start + 86400) {
            const int nx = xFor(now);
            p.setPen(QPen(amber, 1));
            p.drawLine(nx, kPadTop, nx, rulerY + 10);
        }
        if (playing_ && playhead_ > 0) {
            // Playback gets its own line: dotted, in the ribbon's accent, with the
            // time it has reached. The solid line is the frame picked by hand.
            const int px = xFor(playhead_);
            p.setPen(QPen(accent, 2, Qt::DotLine));
            p.drawLine(px, kPadTop, px, rulerY + 10);
            // A reverse run says so on its own chip: the line alone cannot tell you
            // which way the day is going.
            const QString hm = (playDir_ < 0 ? QString("\u25c0 ") : QString())
                               + QDateTime::fromSecsSinceEpoch(playhead_).toString("HH:mm");
            const int tw = QFontMetrics(tiny).horizontalAdvance(hm) + 8;
            const int tx = qBound(0, px - tw / 2, width() - tw);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 225));
            p.drawRoundedRect(QRectF(tx, rulerY + 1, tw, 13), 3, 3);
            p.setPen(QColor(Qt::white));
            p.drawText(QRectF(tx, rulerY + 1, tw, 13), Qt::AlignCenter, hm);
        } else if (selected_) {
            const int sx = xFor(selected_);
            p.setPen(QPen(palette().color(QPalette::Highlight), 2));
            p.drawLine(sx, kPadTop, sx, rulerY + 10);
        }

        // drag: the range being drawn out
        if (dragging_) {
            const qint64 a = qMin(dragA_, dragB_);
            const qint64 b = qMax(dragA_, dragB_);
            const int ax = xFor(a);
            p.setPen(QPen(accent, 1, Qt::DashLine));
            p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 50));
            p.drawRect(QRectF(ax, planY, qMax(4, xFor(b) - ax), kPlanH));
        }

        // hover: the cell under the pointer, named. Forty cells in a lane need a
        // label, not just a dotted outline.
        if (hoverSnap_ >= 0 && !dragging_) {
            const int hx = xFor(hoverSnap_);
            const int hw = qMax(6, int(pxh_ * kSlotSecs / 3600));
            p.setPen(QPen(accent, 1));
            p.setBrush(QColor(accent.red(), accent.green(), accent.blue(), 48));
            p.drawRect(QRectF(hx, planY, hw, kPlanH));

            const QString txt = QString("%1–%2")
                                    .arg(QDateTime::fromSecsSinceEpoch(hoverSnap_).toString("HH:mm"),
                                         QDateTime::fromSecsSinceEpoch(hoverSnap_ + kSlotSecs)
                                             .toString("HH:mm"));
            p.setFont(small);
            const int tw = QFontMetrics(small).horizontalAdvance(txt) + 14;
            const int cx = qBound(2, hx + hw / 2 - tw / 2, qMax(2, width() - tw - 2));
            const QRectF chip(cx, planY - 23, tw, 19);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 185));
            p.drawRoundedRect(chip, 4, 4);
            p.setPen(QColor(Qt::white));
            p.drawText(chip, Qt::AlignCenter, txt);
        }
    }

public:
    // Debug-only: deliver the same press / double-click a mouse would, so the
    // select-versus-edit split can be exercised where synthetic pointer input from
    // outside the app is discarded.
    void probeClick(qint64 epoch, bool dbl)
    {
        const int x = xFor(epoch);      // widget coordinates are content coordinates
        const int y = kPadTop + kCapH + kGap + kPlanH / 2;
        if (x < 0)
            return;
        if (dbl) {
            QMouseEvent d(QEvent::MouseButtonDblClick, QPointF(x, y), QPointF(x, y),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(this, &d);
        } else {
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, y), QPointF(x, y),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(this, &press);
            QMouseEvent rel(QEvent::MouseButtonRelease, QPointF(x, y), QPointF(x, y),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(this, &rel);
        }
    }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton)
            return;
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
            const int px = int(e->position().x());
            const qint64 sn = snapped(px);
            fprintf(stderr, "click x=%d y=%d epochAt=%lld snapped=%lld cellX=%d pxh=%d\n",
                    px, int(e->position().y()), (long long)epochAt(px), (long long)sn,
                    xFor(sn), pxh_);
        }
        const int y = int(e->position().y());
        const int planY = kPadTop + kCapH + kGap;
        const qint64 dayIdx = e->position().x() / qMax<qint64>(1, 24LL * pxh_);
        const QString day = (dayIdx >= 0 && dayIdx < days_.size()) ? days_.at(dayIdx).day : QString();

        if (y >= planY && y < planY + kPlanH) {
            if (const SlotItem *hit = slotAt(int(e->position().x()))) {
                if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                    fprintf(stderr, "ribbon select id=%d\n", hit->id);
                // A single press only selects: the editor is one double-click away,
                // because selecting is what the arrow keys act on.
                selectedSlot_ = hit->id;
                setFocus(Qt::MouseFocusReason);
                update();
                return;
            }
            selectedSlot_ = -1;          // an empty cell starts a new entry instead
            // Press and drag across cells: one entry for the whole stretch.
            dragDay_ = day;
            dragA_ = dragB_ = snapped(int(e->position().x()));
            dragging_ = true;
            pressX_ = int(e->position().x());
            return;
        }
        if (onSeek)
            onSeek(epochAt(int(e->position().x())));
    }

    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton)
            return;
        const int y = int(e->position().y());
        const int planY = kPadTop + kCapH + kGap;
        if (y < planY || y >= planY + kPlanH)
            return;
        if (const SlotItem *hit = slotAt(int(e->position().x()))) {
            if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                fprintf(stderr, "ribbon open id=%d (double click)\n", hit->id);
            selectedSlot_ = hit->id;
            if (onSlotOpen)
                onSlotOpen(hit->id);
        }
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (!dragging_ || e->button() != Qt::LeftButton)
            return;
        dragging_ = false;
        const qint64 a = qMin(dragA_, dragB_);
        const qint64 b = qMax(dragA_, dragB_);
        // A press and release inside one cell is a click, not a zero-length
        // entry: give it the cell it landed on.
        const qint64 end = (b > a) ? b : a + kSlotSecs;
        if (!dragDay_.isEmpty() && onSlotClick)
            onSlotClick(dragDay_, a, end);
        dragDay_.clear();
        update();
    }

    void contextMenuEvent(QContextMenuEvent *ev) override
    {
        const int x = ev->pos().x();
        const SlotItem *hit = slotAt(x);
        if (hit) {
            selectedSlot_ = hit->id;     // keep the keyboard on what the menu acts on
            update();
        }
        QMenu menu(this);
        if (hit) {
            const int id = hit->id;
            const QString st = hit->state;
            auto *done = menu.addAction("Mark done");
            done->setCheckable(true);
            done->setChecked(st == "done");
            auto *missed = menu.addAction("Mark missed");
            missed->setCheckable(true);
            missed->setChecked(st == "missed");
            auto *planned = menu.addAction("Back to planned");
            planned->setCheckable(true);
            planned->setChecked(st == "planned");
            menu.addSeparator();
            auto *edit = menu.addAction("Edit text");
            auto *del = menu.addAction("Delete entry");
            QAction *chosen = menu.exec(ev->globalPos());
            if (!chosen)
                return;
            if (chosen == done && onSlotState) onSlotState(id, "done");
            else if (chosen == missed && onSlotState) onSlotState(id, "missed");
            else if (chosen == planned && onSlotState) onSlotState(id, "planned");
            else if (chosen == edit && onSlotOpen) onSlotOpen(id);
            else if (chosen == del && onSlotDelete) onSlotDelete(id);
            return;
        }
        const qint64 snap = snapped(x);
        auto *add = menu.addAction("New entry here");
        if (menu.exec(ev->globalPos()) == add && onSlotNew) {
            const qint64 dayIdx = x / qMax<qint64>(1, 24LL * pxh_);
            if (dayIdx >= 0 && dayIdx < days_.size())
                onSlotNew(days_.at(int(dayIdx)).day, snap, snap + kSlotSecs);
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        const int x = int(e->position().x());
        if (dragging_) {
            const qint64 cell = snapped(x);
            const qint64 b = cell + (cell < dragA_ ? 0 : kSlotSecs);
            dragB_ = qMax(dragA_, b);
            update();
            return;
        }
        // Which half hour is under the pointer? A lane of forty cells with no
        // labels is impossible to aim at without an answer to that.
        const int planY = kPadTop + kCapH + kGap;
        const int y = int(e->position().y());
        const SlotItem *hoverHit = slotAt(x);
        const bool inLane = y >= planY && y < planY + kPlanH;
        const qint64 hs = (inLane && !hoverHit) ? snapped(x) : -1;
        if (hs != hoverSnap_) {
            hoverSnap_ = hs;
            update();                       // the chip only belongs over empty cells
        }
        // The toolbar readout follows both: a block reports its own span.
        const qint64 rs = hoverHit ? hoverHit->start : (hs >= 0 ? hs : 0);
        const qint64 re = hoverHit ? hoverHit->end : (hs >= 0 ? hs + kSlotSecs : 0);
        if (rs != hoverReadStart_ || re != hoverReadEnd_) {
            hoverReadStart_ = rs;
            hoverReadEnd_ = re;
            if (onHover)
                onHover(rs, re);
        }
        if (x == hoverX_)
            return;
        hoverX_ = x;
        const SlotItem *hit = slotAt(x);
        setToolTip(hit ? QString("%1–%2  %3   [%4]")
                             .arg(QDateTime::fromSecsSinceEpoch(hit->start).toString("HH:mm"),
                                  QDateTime::fromSecsSinceEpoch(hit->end).toString("HH:mm"),
                                  hit->text, hit->state)
                       : QString());
        update();
    }

    void leaveEvent(QEvent *) override
    {
        hoverX_ = -1;
        hoverSnap_ = -1;
        hoverReadStart_ = hoverReadEnd_ = 0;
        if (onHover)
            onHover(0, 0);
        update();
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "ribbon key=%d selected=%d\n", e->key(), selectedSlot_);
        if (selectedSlot_ >= 0) {
            if (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right) {
                const int minutes = e->key() == Qt::Key_Left ? -15 : 15;
                if (onSlotShift) {
                    onSlotShift(selectedSlot_, minutes);
                    e->accept();
                    return;
                }
            }
            // Ctrl+D on the selection, so a block can be marked done or planned
            // without the mouse; inside the editor the same chord exists already.
            if (e->key() == Qt::Key_D && (e->modifiers() & Qt::ControlModifier)) {
                if (const SlotItem *hit = slotById(selectedSlot_)) {
                    const QString next = hit->state == QStringLiteral("done")
                                             ? QStringLiteral("planned")
                                             : QStringLiteral("done");
                    if (onSlotState) {
                        onSlotState(selectedSlot_, next);
                        e->accept();
                        return;
                    }
                }
            }
            if (e->key() == Qt::Key_Escape) {
                selectedSlot_ = -1;
                update();
                e->accept();
                return;
            }
        }
        QWidget::keyPressEvent(e);
    }

    void wheelEvent(QWheelEvent *e) override
    {
        const int dir = e->angleDelta().y() > 0 || e->angleDelta().x() > 0 ? 1 : -1;
        if (e->modifiers() & Qt::ControlModifier) {
            if (onZoom) onZoom(dir);
            return;
        }
        const int px = (e->modifiers() & Qt::ShiftModifier) ? int(24LL * pxh_)
                                                           : qMax(30, pxh_);
        if (onScrollBy) onScrollBy(-dir * px);
        e->accept();
    }

private:
    qint64 snapped(int x) const
    {
        const qint64 t = epochAt(x);
        if (days_.isEmpty())
            return t;
        // Find the day by its own epoch range. Deriving it from t/86400 divided
        // by the first day's start goes wrong wherever the local offset is not a
        // whole number of days: in IST that landed on tomorrow's midnight, and
        // truncating the negative difference snapped every cell half an hour late.
        qint64 base = days_.first().start;
        for (const RibbonDay &d : days_) {
            if (t >= d.start && t < d.start + 86400) {
                base = d.start;
                break;
            }
        }
        return base + ((t - base) / kSlotSecs) * kSlotSecs;
    }

    const SlotItem *slotById(int id) const
    {
        for (const RibbonDay &d : days_)
            for (const SlotItem &slot : d.plans)
                if (slot.id == id)
                    return &slot;
        return nullptr;
    }

    const SlotItem *slotAt(int x) const
    {
        if (days_.isEmpty())
            return nullptr;
        const qint64 dayIdx = x / qMax<qint64>(1, 24LL * pxh_);
        if (dayIdx < 0 || dayIdx >= days_.size())
            return nullptr;
        const qint64 t = epochAt(x);
        for (const SlotItem &s : days_.at(int(dayIdx)).plans)
            if (t >= s.start && t < s.end)
                return &s;
        return nullptr;
    }

    QVector<RibbonDay> days_;
    int pxh_ = 60;
    qint64 selected_ = 0;
    QCursor infoCursor_;
    bool haveInfoCursor_ = false;
    int hoverX_ = -1;
    qint64 hoverSnap_ = -1;                  // empty cell under the pointer (draws the chip)
    qint64 hoverReadStart_ = 0;              // what the toolbar readout is showing
    qint64 hoverReadEnd_ = 0;
    bool dragging_ = false;
    int pressX_ = -1;
    QString dragDay_;
    int selectedSlot_ = -1;
    qint64 dragA_ = 0;
    qint64 dragB_ = 0;
};

} // namespace


// ---- the selected set, in page order -------------------------------------
// A grid of the selection was the first design and it was wrong: nine cells turn a
// readable frame into a thumbnail, and reordering inside a scrolling grid moves the
// drag targets under the pointer. One row of cells keeps the preview at full size,
// keeps the order linear, and gives the keyboard a place to work.
class FilmStrip : public QWidget
{
public:
    std::function<void(const QString &)> onPick;    // a cell was clicked
    std::function<void()> onReorder;
    std::function<void(const QString &)> onRemove;
    std::function<void()> onCurrent;      // the strip's current cell moved

    explicit FilmStrip(QWidget *parent = nullptr) : QWidget(parent)
    {
        setFixedHeight(kHeight + 2);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setToolTip("Drag to reorder. Alt+Left/Right moves the current frame. "
                   "The × in a cell's corner drops it from the set.");
    }

    void setPaths(const QStringList &paths)
    {
        if (paths == paths_) {
            update();
            return;
        }
        paths_ = paths;
        thumbs_.clear();
        // qBound asserts when the range is empty (max < min), so an empty set is
        // handled before it: deselecting everything must not take the panel down.
        cur_ = paths_.isEmpty() ? 0 : qBound(0, cur_, int(paths_.size()) - 1);
        scroll_ = 0;
        update();
    }
    QStringList paths() const { return paths_; }
    int current() const { return cur_; }
    void setCurrent(int i)
    {
        if (paths_.isEmpty())
            return;
        if (cur_ == qBound(0, i, int(paths_.size()) - 1))
            return;
        cur_ = qBound(0, i, int(paths_.size()) - 1);
        ensureVisible();
        update();
        if (onCurrent)
            onCurrent();
    }

    void moveCurrent(int delta)
    {
        const int to = cur_ + delta;
        if (cur_ < 0 || to < 0 || to >= paths_.size())
            return;
        paths_.move(cur_, to);
        cur_ = to;
        ensureVisible();
        update();
        if (onReorder)
            onReorder();
        if (onCurrent)
            onCurrent();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor edge = palette().color(QPalette::Mid);
        const QColor accent = palette().color(QPalette::Highlight);
        for (int i = 0; i < paths_.size(); ++i) {
            const int x = i * kCell - scroll_;
            if (x + kCell < 0 || x > width())
                continue;
            const QRect cell(x + 2, 2, kCell - 6, kHeight - 2);
            const QPixmap &pm = thumb(paths_.at(i));
            p.setPen(Qt::NoPen);
            p.setBrush(palette().color(QPalette::Base));
            p.drawRoundedRect(cell, 4, 4);
            if (!pm.isNull()) {
                const QRect inner = cell.adjusted(3, 3, -3, -16);
                QPixmap scaled = pm.scaled(inner.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
                p.drawPixmap(inner.center().x() - scaled.width() / 2,
                             inner.center().y() - scaled.height() / 2, scaled);
            }
            p.setPen(QPen(i == cur_ ? accent : edge, i == cur_ ? 2 : 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(cell, 4, 4);
            // A cell carries its own exit: one small cross, top right, always there so
            // the gesture does not have to be remembered.
            const QRect close = closeRect(i);
            QColor shade = palette().color(QPalette::Text);
            shade.setAlpha(i == cur_ ? 235 : 150);
            p.setPen(QPen(shade, 1.4));
            const QRectF c = QRectF(close).adjusted(3.5, 3.5, -3.5, -3.5);
            p.drawLine(c.topLeft(), c.bottomRight());
            p.drawLine(c.topRight(), c.bottomLeft());

            p.setPen(palette().color(QPalette::Text));
            QFont f = font();
            f.setPointSizeF(f.pointSizeF() * 0.85);
            p.setFont(f);
            p.drawText(cell.adjusted(4, 0, -4, -2), Qt::AlignLeft | Qt::AlignBottom, QString::number(i + 1));
        }
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        pressIdx_ = indexAt(e->pos());
        pressPos_ = e->pos();
        dragging_ = false;
        if (pressIdx_ >= 0 && closeRect(pressIdx_).contains(e->pos())) {
            const QString gone = paths_.at(pressIdx_);
            pressIdx_ = -1;
            if (onRemove)
                onRemove(gone);
            return;
        }
        if (pressIdx_ >= 0) {
            cur_ = pressIdx_;
            update();
        }
    }

    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (pressIdx_ < 0 || !(e->buttons() & Qt::LeftButton))
            return;
        if (!dragging_ && (e->pos() - pressPos_).manhattanLength() < 8)
            return;
        dragging_ = true;
        const int to = qBound(0, indexAt(e->pos()), paths_.size() - 1);
        if (to != pressIdx_) {
            paths_.move(pressIdx_, to);
            cur_ = pressIdx_ = to;
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (dragging_) {
            dragging_ = false;
            if (onReorder)
                onReorder();
        } else if (pressIdx_ >= 0) {
            if (e->button() == Qt::RightButton) {
                if (onRemove)
                    onRemove(paths_.at(pressIdx_));
            } else if (onPick) {
                onPick(paths_.at(pressIdx_));
            }
        }
        pressIdx_ = -1;
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if ((e->modifiers() & Qt::AltModifier) && e->key() == Qt::Key_Left) {
            moveCurrent(-1);
            return;
        }
        if ((e->modifiers() & Qt::AltModifier) && e->key() == Qt::Key_Right) {
            moveCurrent(1);
            return;
        }
        if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
            if (cur_ >= 0 && cur_ < paths_.size() && onRemove)
                onRemove(paths_.at(cur_));
            return;
        }
        if (e->key() == Qt::Key_Left || e->key() == Qt::Key_Right) {
            setCurrent(cur_ + (e->key() == Qt::Key_Left ? -1 : 1));
            if (onPick && cur_ >= 0)
                onPick(paths_.at(cur_));
            return;
        }
        QWidget::keyPressEvent(e);
    }

    void wheelEvent(QWheelEvent *e) override
    {
        const int content = paths_.size() * kCell;
        const int maxScroll = qMax(0, content - width());
        if (maxScroll == 0)
            return;
        scroll_ = qBound(0, scroll_ - e->angleDelta().y() / 2, maxScroll);
        update();
    }

private:
    static constexpr int kCell = 104;
    static constexpr int kHeight = 78;

    QRect closeRect(int i) const
    {
        const QRect cell(i * kCell - scroll_ + 2, 2, kCell - 6, kHeight - 2);
        return QRect(cell.right() - 15, cell.top() + 3, 13, 13);
    }

    int indexAt(const QPoint &pt) const
    {
        const int i = (pt.x() + scroll_) / kCell;
        return (i >= 0 && i < paths_.size()) ? i : -1;
    }

    void ensureVisible()
    {
        if (cur_ < 0)
            return;
        const int x = cur_ * kCell;
        if (x < scroll_)
            scroll_ = x;
        else if (x + kCell > scroll_ + width())
            scroll_ = x + kCell - width();
        scroll_ = qMax(0, scroll_);
    }

    const QPixmap &thumb(const QString &path)
    {
        auto it = thumbs_.find(path);
        if (it != thumbs_.end())
            return it.value();
        QPixmap pm(path);
        return thumbs_.insert(path, pm).value();
    }

    QStringList paths_;
    QHash<QString, QPixmap> thumbs_;
    int cur_ = 0;
    int scroll_ = 0;
    int pressIdx_ = -1;
    bool dragging_ = false;
    QPoint pressPos_;
};


// ---- annotating a slide ---------------------------------------------------
// Marks are kept as data, in fractions of the picture, so the same file draws them
// at 1600 in the panel and at 1280 in the note, and so a wrong arrow can be undone.
// Only two primitives: an arrow, and a label with its own colour, plate and face.
struct AnnMark
{
    bool arrow = true;
    QPointF a;                 // arrow start, or a label's top-left corner
    QPointF b;                 // arrow end
    QString text;
    QString font = "hand";
    QString color = "#ffffff";
    QString bg = "#1b1b1f";
    double alpha = 0.85;
    double size = 0.035;
};

static QString dlFontsDir()
{
    // Four places, because a panel started with a different HOME (a test instance, a
    // second account) still has to find the faces the note renderer will use.
    const QStringList candidates{
        qEnvironmentVariable("DAYLAPSE_FONTS"),
        QDir::homePath() + "/.local/share/daylapse/fonts",
        QCoreApplication::applicationDirPath() + "/../share/daylapse/fonts",
        QCoreApplication::applicationDirPath() + "/../assets/fonts",
    };
    for (const QString &c : candidates)
        if (!c.isEmpty() && QFileInfo::exists(c + "/OFL.txt"))
            return QDir::cleanPath(c);
    return {};
}

// The panel and the note renderer must read the same file: a face resolved by name
// would differ between machines, and the note would not match what was placed.
static QString dlFontFamily(const QString &key)
{
    static QHash<QString, QString> cache;
    if (cache.contains(key))
        return cache.value(key);
    const QString file = key == "hand"       ? "PatrickHand-Regular.ttf"
                         : key == "script"   ? "IndieFlower-Regular.ttf"
                                             : QString();
    QString family;
    if (!file.isEmpty()) {
        const QString path = dlFontsDir() + "/" + file;
        const int id = QFileInfo::exists(path) ? QFontDatabase::addApplicationFont(path) : -1;
        if (id >= 0)
            family = QFontDatabase::applicationFontFamilies(id).value(0);
    }
    cache.insert(key, family);
    return family;
}

class AnnView : public QGraphicsView
{
public:
    // kind: 0 = press, 1 = move, 2 = release; the window decides what each means
    std::function<void(QPointF, int)>    onMouse;
    std::function<void(QPointF)>         onHover;
    std::function<void(int, Qt::KeyboardModifiers)> onKey;

    explicit AnnView(QWidget *parent = nullptr) : QGraphicsView(parent)
    {
        setRenderHint(QPainter::Antialiasing, true);
        setRenderHint(QPainter::SmoothPixmapTransform, true);
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        setDragMode(QGraphicsView::NoDrag);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setFrameShape(QFrame::NoFrame);
    }

protected:
    void mousePressEvent(QMouseEvent *ev) override
    {
        if (ev->button() == Qt::LeftButton) {
            if (onMouse)
                onMouse(mapToScene(ev->pos()), 0);
            ev->accept();
            return;
        }
        QGraphicsView::mousePressEvent(ev);
    }
    void mouseMoveEvent(QMouseEvent *ev) override
    {
        if (onHover)
            onHover(mapToScene(ev->pos()));
        if (ev->buttons() & Qt::LeftButton) {
            if (onMouse)
                onMouse(mapToScene(ev->pos()), 1);
            ev->accept();
            return;
        }
        QGraphicsView::mouseMoveEvent(ev);
    }
    void mouseReleaseEvent(QMouseEvent *ev) override
    {
        if (ev->button() == Qt::LeftButton) {
            if (onMouse)
                onMouse(mapToScene(ev->pos()), 2);
            ev->accept();
            return;
        }
        QGraphicsView::mouseReleaseEvent(ev);
    }
    void keyPressEvent(QKeyEvent *ev) override
    {
        const int k = ev->key();
        const bool handling = k == Qt::Key_Delete || k == Qt::Key_Backspace
                              || k == Qt::Key_Left || k == Qt::Key_Right
                              || k == Qt::Key_Up || k == Qt::Key_Down;
        if (onKey && handling) {
            onKey(k, ev->modifiers());
            ev->accept();
            return;
        }
        QGraphicsView::keyPressEvent(ev);
    }
    void wheelEvent(QWheelEvent *ev) override
    {
        const double step = ev->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
        scale(step, step);
        ev->accept();
    }
};

// ---- annotating a slide ---------------------------------------------------
// Marks are kept as data, in fractions of the picture, so the same file draws them
// at 1600 in the panel and at 1280 in the note, and so a wrong mark can be undone.
// Three tools: arrow, label, and a select/hand mode that moves what is already there —
// a pointer drawn to the wrong word is the common case, so adjusting had to be a drag,
// not a redraw.
class AnnotateWindow : public QDialog
{
public:
    std::function<QString(const QString &)> sidecarPath;   // frame -> json file

    explicit AnnotateWindow(const QString &framePath, QWidget *parent = nullptr)
        : QDialog(parent), framePath_(framePath)
    {
        setWindowTitle("Annotate — " + QFileInfo(framePath).fileName());
        setWindowFlag(Qt::WindowMaximizeButtonHint, true);
        resize(1200, 820);
        image_ = QPixmap(framePath);
        if (image_.isNull()) {
            QMessageBox::warning(this, "Annotate", "This frame could not be read.");
            return;
        }
        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(10, 8, 10, 8);
        lay->setSpacing(8);

        auto *bar = new QHBoxLayout;
        bar->setSpacing(6);
        arrowBtn_ = new QPushButton(QString::fromUtf8("↗ Arrow"), this);
        textBtn_ = new QPushButton("T Text", this);
        for (QPushButton *b : {arrowBtn_, textBtn_}) {
            b->setCheckable(true);
            b->setFixedHeight(26);
        }
        arrowBtn_->setToolTip("Drag from the label to the thing it points at; click again to stop (A)");
        textBtn_->setToolTip("Click where the label should start, then type; click again to stop (T)");
        toolHint_ = new QLabel("Move: drag a label, its corner, or an arrow's ends", this);
        toolHint_->setStyleSheet("color: palette(mid);");

        fontCombo_ = new QComboBox(this);
        addComboItem(fontCombo_, "Sans", "sans");
        addComboItem(fontCombo_, "Hand", "hand");
        addComboItem(fontCombo_, "Script", "script");
        fontCombo_->setCurrentIndex(1);
        fontCombo_->setFixedHeight(26);
        fontCombo_->setMinimumWidth(96);
        // The label box ignores padding under Breeze; the inset is in the item text (see
        // addComboItem). The popup list is styled separately, and that one does work.
        fontCombo_->view()->setStyleSheet("QAbstractItemView { padding-left: 4px; }");

        textColorBtn_ = new QPushButton("Text", this);
        plateBtn_ = new QPushButton("Plate", this);
        plateNone_ = new QCheckBox("no plate", this);
        textColorBtn_->setFixedHeight(26);
        plateBtn_->setFixedHeight(26);
        textColorBtn_->setToolTip("Colour of the writing; arrows use it too");
        plateBtn_->setToolTip("Colour of the plate behind the writing");
        plateNone_->setToolTip("Write straight on the slide, with no plate");
        paintSwatch();

        undoBtn_ = new QPushButton(QString::fromUtf8("↶ Undo"), this);
        doneBtn_ = new QPushButton("Done", this);
        cancelBtn_ = new QPushButton("Cancel", this);
        for (QPushButton *b : {undoBtn_, doneBtn_, cancelBtn_})
            b->setFixedHeight(26);
        doneBtn_->setDefault(true);

        bar->addWidget(arrowBtn_, 0);
        bar->addWidget(textBtn_, 0);
        bar->addSpacing(6);
        bar->addWidget(toolHint_, 0);
        bar->addSpacing(10);
        bar->addWidget(fontCombo_, 0);
        bar->addWidget(textColorBtn_, 0);
        bar->addWidget(plateBtn_, 0);
        bar->addWidget(plateNone_, 0);
        bar->addStretch(1);
        bar->addWidget(undoBtn_, 0);
        bar->addWidget(cancelBtn_, 0);
        bar->addWidget(doneBtn_, 0);

        scene_ = new QGraphicsScene(this);
        scene_->setSceneRect(image_.rect());
        scene_->addPixmap(image_);
        view_ = new AnnView(this);
        view_->setScene(scene_);
        lay->addLayout(bar);
        lay->addWidget(view_, 1);

        view_->onMouse = [this](QPointF pt, int kind) { onMouse(pt, kind); };
        view_->onHover = [this](QPointF pt) { onHover(pt); };
        view_->onKey = [this](int key, Qt::KeyboardModifiers mods) { onKey(key, mods); };

        connect(arrowBtn_, &QPushButton::clicked, this, [this] {
            setTool(tool_ == Tool::Arrow ? Tool::Select : Tool::Arrow);
        });
        connect(textBtn_, &QPushButton::clicked, this, [this] {
            setTool(tool_ == Tool::Text ? Tool::Select : Tool::Text);
        });
        connect(fontCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) { font_ = fontCombo_->currentData().toString(); });
        connect(textColorBtn_, &QPushButton::clicked, this, [this] {
            const QColor c = QColorDialog::getColor(textColor_, this, "Ink colour");
            if (c.isValid()) {
                textColor_ = c;
                paintSwatch();
                if (selected_ >= 0 && !marks_[selected_].arrow) {
                    marks_[selected_].color = c.name();
                    rebuild();
                }
            }
        });
        connect(plateBtn_, &QPushButton::clicked, this, [this] {
            const QColor c = QColorDialog::getColor(plateColor_, this, "Plate colour");
            if (c.isValid()) {
                plateColor_ = c;
                plateNone_->setChecked(false);
                paintSwatch();
            }
        });
        connect(plateNone_, &QCheckBox::toggled, this, [this] { paintSwatch(); });
        connect(undoBtn_, &QPushButton::clicked, this, [this] {
            if (!marks_.isEmpty()) {
                marks_.removeLast();
                selected_ = -1;
            }
            rebuild();
        });
        new QShortcut(QKeySequence("A"), this, [this] {
            setTool(tool_ == Tool::Arrow ? Tool::Select : Tool::Arrow);
        });
        new QShortcut(QKeySequence("T"), this, [this] {
            setTool(tool_ == Tool::Text ? Tool::Select : Tool::Text);
        });
        connect(doneBtn_, &QPushButton::clicked, this, [this] {
            if (save())
                accept();
        });
        connect(cancelBtn_, &QPushButton::clicked, this, &QDialog::reject);
    }

    void setStyle(const QString &font, const QString &color, const QString &bg, double alpha)
    {
        if (!font.isEmpty()) {
            font_ = font;
            const int i = fontCombo_->findData(font);
            if (i >= 0)
                fontCombo_->setCurrentIndex(i);
        }
        if (QColor(color).isValid())
            textColor_ = QColor(color);
        if (!bg.isEmpty() && bg != "none") {
            plateColor_ = QColor(bg);
            plateNone_->setChecked(false);
        } else if (bg == "none") {
            plateNone_->setChecked(true);
        }
        if (alpha > 0)
            alpha_ = alpha;
        paintSwatch();
    }

    void addArrow(QPointF a, QPointF b)
    {
        AnnMark m;
        m.arrow = true;
        m.a = norm(a);
        m.b = norm(b);
        m.color = textColor_.name();
        m.font = font_;
        marks_ << m;
        selected_ = marks_.size() - 1;
        rebuild();
    }

    void addLabel(const QString &text, QPointF at)
    {
        if (text.trimmed().isEmpty())
            return;
        AnnMark m;
        m.arrow = false;
        m.a = norm(at);
        m.text = text;
        m.font = font_;
        m.color = textColor_.name();
        m.bg = plateNone_->isChecked() ? QString() : plateColor_.name();
        m.alpha = alpha_;
        m.size = size_;
        marks_ << m;
        selected_ = marks_.size() - 1;
        rebuild();
    }

    int markCount() const { return marks_.size(); }

    QSize imageSize() const { return image_.size(); }

    void saveNow() { save(); }

    int markCountPublic() const { return marks_.size(); }

    void loadExisting()
    {
        if (!sidecarPath || framePath_.isEmpty())
            return;
        const QString path = sidecarPath(framePath_);
        QFile fh(path);
        if (!fh.open(QIODevice::ReadOnly))
            return;
        const QJsonObject root = QJsonDocument::fromJson(fh.readAll()).object();
        for (const QJsonValue &v : root.value("arrows").toArray()) {
            const QJsonObject o = v.toObject();
            const QJsonArray from = o.value("from").toArray();
            const QJsonArray to = o.value("to").toArray();
            if (from.size() < 2 || to.size() < 2)
                continue;
            AnnMark m;
            m.arrow = true;
            m.a = QPointF(from[0].toDouble(), from[1].toDouble());
            m.b = QPointF(to[0].toDouble(), to[1].toDouble());
            m.color = o.value("color").toString("#ff3b30");
            marks_ << m;
        }
        for (const QJsonValue &v : root.value("labels").toArray()) {
            const QJsonObject o = v.toObject();
            const QJsonArray at = o.value("at").toArray();
            if (at.size() < 2 || o.value("text").toString().isEmpty())
                continue;
            AnnMark m;
            m.arrow = false;
            m.a = QPointF(at[0].toDouble(), at[1].toDouble());
            m.text = o.value("text").toString();
            m.font = o.value("font").toString("hand");
            m.color = o.value("color").toString("#ffffff");
            m.bg = o.value("bg").toString();
            m.alpha = o.value("bg_alpha").toDouble(0.85);
            m.size = o.value("size").toDouble(0.035);
            marks_ << m;
        }
        rebuild();
    }

    void fit()
    {
        if (view_ && scene_)
            view_->fitInView(scene_->sceneRect(), Qt::KeepAspectRatio);
    }

protected:
    void showEvent(QShowEvent *ev) override
    {
        QDialog::showEvent(ev);
        fit();
    }

private:
    enum class Tool { Select, Arrow, Text };

    QPointF norm(QPointF scenePt) const
    {
        const double w = qMax(1, image_.width());
        const double h = qMax(1, image_.height());
        return QPointF(qBound(0.0, scenePt.x() / w, 1.0), qBound(0.0, scenePt.y() / h, 1.0));
    }

    void setTool(Tool t)
    {
        tool_ = t;
        arrowBtn_->setChecked(t == Tool::Arrow);
        textBtn_->setChecked(t == Tool::Text);
        view_->setCursor(t == Tool::Select ? Qt::OpenHandCursor : Qt::CrossCursor);
        toolHint_->setText(t == Tool::Arrow ? "Drag from tail to head"
                            : t == Tool::Text ? "Click where the label should start"
                                              : "Move: drag a label, its corner, or an arrow's ends; arrows nudge");
        if (t == Tool::Select)
            selected_ = selected_;      // keep the selection so its ends stay grabbable
        else
            selected_ = -1;
        rebuild();
    }

    void paintSwatch()
    {
        textColorBtn_->setStyleSheet(
            QString("QPushButton { background: %1; color: %2; border-radius: 4px; "
                    "padding: 0 8px; border: 1px solid palette(mid); }")
                .arg(textColor_.name(),
                     textColor_.lightnessF() > 0.6 ? "#000000" : "#ffffff"));
        plateBtn_->setStyleSheet(
            plateNone_->isChecked()
                ? QString("QPushButton { border-radius: 4px; padding: 0 8px; "
                          "border: 1px dashed palette(mid); color: palette(mid); }")
                : QString("QPushButton { background: %1; color: %2; border-radius: 4px; "
                          "padding: 0 8px; border: 1px solid palette(mid); }")
                      .arg(plateColor_.name(),
                           plateColor_.lightnessF() > 0.6 ? "#000000" : "#ffffff"));
    }

    // ---- geometry, shared by drawing and by hit-testing -------------------
    QFont markFont(const AnnMark &m) const
    {
        QFont f;
        const QString family = dlFontFamily(m.font);
        if (!family.isEmpty())
            f.setFamily(family);
        f.setPixelSize(qMax(10, int(std::round(m.size * image_.width()))));
        return f;
    }

    QRectF plateRect(const AnnMark &m) const
    {
        QFontMetricsF fm(markFont(m));
        const QRectF tb = fm.boundingRect(QRectF(), Qt::AlignLeft | Qt::AlignTop, m.text);
        const double padx = std::round(m.size * image_.width() * 0.45);
        const double pady = std::round(m.size * image_.width() * 0.26);
        const QPointF topLeft(m.a.x() * image_.width(), m.a.y() * image_.height());
        return QRectF(topLeft, QSizeF(tb.width() + padx, tb.height() + pady));
    }

    QPointF sceneA(const AnnMark &m) const
    {
        return QPointF(m.a.x() * image_.width(), m.a.y() * image_.height());
    }
    QPointF sceneB(const AnnMark &m) const
    {
        return QPointF(m.b.x() * image_.width(), m.b.y() * image_.height());
    }

    double tol() const
    {
        return 10.0 / qMax(0.05, view_->transform().m11());   // ten screen pixels
    }

    // 0 = nothing, otherwise index+1 in hi; part 0 = body, 1 = tail, 2 = head
    int hitTest(QPointF pt, int &part, int &index) const
    {
        const double t = tol();
        for (int i = marks_.size() - 1; i >= 0; --i) {
            const AnnMark &m = marks_.at(i);
            if (m.arrow) {
                const QPointF a = sceneA(m), b = sceneB(m);
                if (QLineF(pt, a).length() <= t) {
                    part = 1; index = i; return 1;
                }
                if (QLineF(pt, b).length() <= t) {
                    part = 2; index = i; return 1;
                }
                // distance to the segment
                const QPointF ab = b - a;
                const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
                if (len2 > 1) {
                    const double u = qBound(0.0, ((pt - a).x() * ab.x() + (pt - a).y() * ab.y()) / len2, 1.0);
                    const QPointF proj = a + ab * u;
                    if (QLineF(pt, proj).length() <= t) {
                        part = 0; index = i; return 1;
                    }
                }
            } else {
                const QRectF r = plateRect(m);
                // the grip is checked first, so the corner wins over the body
                if (i == selected_
                    && QLineF(pt, r.bottomRight()).length() <= qMax(tol(), 14.0)) {
                    part = 3; index = i; return 1;
                }
                if (r.adjusted(-2, -2, 2, 2).contains(pt)) {
                    part = 0; index = i; return 1;
                }
            }
        }
        part = 0; index = -1;
        return 0;
    }

    void onHover(QPointF pt)
    {
        if (tool_ != Tool::Select) {
            view_->viewport()->setCursor(Qt::CrossCursor);
            return;
        }
        int part = 0, idx = -1;
        const bool hit = hitTest(pt, part, idx) != 0;
        view_->viewport()->setCursor(hit ? (part == 0 ? Qt::SizeAllCursor : Qt::CrossCursor)
                                         : Qt::OpenHandCursor);
    }

    void onMouse(QPointF pt, int kind)
    {
        if (kind == 0) {                                    // press
            view_->setFocus();          // so Delete reaches the mark
            if (tool_ == Tool::Arrow) {
                arrowStart_ = pt;
                drawing_ = true;
                return;
            }
            if (tool_ == Tool::Text) {
                askText(pt);
                return;
            }
            int part = 0, idx = -1;
            if (!hitTest(pt, part, idx)) {
                selected_ = -1;
                rebuild();
                return;
            }
            selected_ = idx;
            dragPart_ = part;
            dragOffset_ = pt;
            dragging_ = true;
            if (part == 3) {
                const AnnMark &m = marks_.at(idx);
                resizeStart_ = m.size;
                resizeWidth_ = qMax(12.0, plateRect(m).width());
                resizeLeft_ = plateRect(m).left();
            }
            rebuild();
            return;
        }
        if (kind == 1) {                                    // move
            if (tool_ == Tool::Arrow && drawing_) {
                previewTo_ = pt;
                rebuild();
                return;
            }
            if (!dragging_ || selected_ < 0)
                return;
            AnnMark &m = marks_[selected_];
            const QPointF delta = pt - dragOffset_;
            dragOffset_ = pt;
            const double W = image_.width(), H = image_.height();
            if (m.arrow) {
                if (dragPart_ == 1)
                    m.a = norm(sceneA(m) + delta);
                else if (dragPart_ == 2)
                    m.b = norm(sceneB(m) + delta);
                else {                                      // whole arrow
                    m.a = norm(sceneA(m) + delta);
                    m.b = norm(sceneB(m) + delta);
                }
            } else if (dragPart_ == 3) {
                // Dragging the corner scales the writing, and the plate follows it: one
                // number (size) drives both, so the label never deforms.
                const double ratio = (pt.x() - resizeLeft_) / resizeWidth_;
                m.size = qBound(0.012, resizeStart_ * qMax(0.15, ratio), 0.16);
            } else {
                m.a = norm(sceneA(m) + delta);
            }
            Q_UNUSED(W);
            Q_UNUSED(H);
            rebuild();
            return;
        }
        // release
        if (tool_ == Tool::Arrow && drawing_) {
            drawing_ = false;
            if ((pt - arrowStart_).manhattanLength() > image_.width() * 0.01) {
                addArrow(arrowStart_, pt);
                setTool(Tool::Select);       // the arrow just drawn is now adjustable
            } else {
                rebuild();
            }
            previewTo_ = QPointF();
            return;
        }
        dragging_ = false;
        dragPart_ = 0;
    }

    void askText(QPointF at)
    {
        bool ok = false;
        const QString text = QInputDialog::getText(this, "Label", "Text on the slide:",
                                                   QLineEdit::Normal, lastText_, &ok);
        if (ok && !text.trimmed().isEmpty()) {
            lastText_ = text;
            addLabel(text, at);
            setTool(Tool::Select);           // placed; now it can be dragged into place
        }
    }

    void onKey(int key, Qt::KeyboardModifiers mods)
    {
        if (key == Qt::Key_Delete || key == Qt::Key_Backspace) {
            removeSelected();
            return;
        }
        if (selected_ < 0 || selected_ >= marks_.size())
            return;
        // One screen pixel per press, ten with Shift: what the eye sees move is what moves.
        const double step = (mods & (Qt::ShiftModifier | Qt::ControlModifier)) ? 10.0 : 1.0;
        const double px = step / qMax(0.05, view_->transform().m11());
        QPointF d;
        if (key == Qt::Key_Left)
            d = QPointF(-px, 0);
        else if (key == Qt::Key_Right)
            d = QPointF(px, 0);
        else if (key == Qt::Key_Up)
            d = QPointF(0, -px);
        else if (key == Qt::Key_Down)
            d = QPointF(0, px);
        else
            return;
        AnnMark &m = marks_[selected_];
        if (m.arrow) {
            m.a = norm(sceneA(m) + d);
            m.b = norm(sceneB(m) + d);
        } else {
            m.a = norm(sceneA(m) + d);
        }
        rebuild();
    }

    void removeSelected()
    {
        if (selected_ < 0 || selected_ >= marks_.size())
            return;
        marks_.removeAt(selected_);
        selected_ = -1;
        rebuild();
    }

    void rebuild()
    {
        for (QGraphicsItem *it : scene_->items())
            if (it->type() == QGraphicsLineItem::Type || it->type() == QGraphicsPolygonItem::Type
                || it->type() == QGraphicsSimpleTextItem::Type
                || it->type() == QGraphicsRectItem::Type
                || it->type() == QGraphicsEllipseItem::Type)
                delete it;
        const double W = image_.width();
        for (int i = 0; i < marks_.size(); ++i) {
            const AnnMark &m = marks_.at(i);
            if (m.arrow) {
                const QPointF a = sceneA(m);
                QPointF b = sceneB(m);
                if (drawing_ && i == marks_.size() - 1 && tool_ == Tool::Arrow)
                    b = previewTo_;
                const double width = qMax(2.0, 0.0045 * W);
                const double head = qMax(9.0, 0.017 * W);
                const double ang = std::atan2(b.y() - a.y(), b.x() - a.x());
                const QPointF shaftEnd(b.x() - head * 0.8 * std::cos(ang),
                                       b.y() - head * 0.8 * std::sin(ang));
                auto *line = scene_->addLine(QLineF(a, shaftEnd),
                                             QPen(QColor(m.color), width, Qt::SolidLine, Qt::RoundCap));
                line->setZValue(10);
                QPolygonF headPoly;
                headPoly << b
                         << QPointF(b.x() - head * std::cos(ang - 0.42),
                                    b.y() - head * std::sin(ang - 0.42))
                         << QPointF(b.x() - head * std::cos(ang + 0.42),
                                    b.y() - head * std::sin(ang + 0.42));
                auto *poly = scene_->addPolygon(headPoly, QPen(Qt::NoPen), QBrush(QColor(m.color)));
                poly->setZValue(10);
                if (i == selected_) {
                    // the two ends are the handles: drag either to correct the pointer
                    const double r = qMax(5.0, 8.0 / qMax(0.05, view_->transform().m11()));
                    for (const QPointF &p : {a, b}) {
                        auto *h = scene_->addEllipse(QRectF(p.x() - r, p.y() - r, r * 2, r * 2),
                                                     QPen(QColor(m.color), 2), QBrush(Qt::white));
                        h->setZValue(13);
                    }
                }
                continue;
            }
            const QRectF plate = plateRect(m);
            if (!m.bg.isEmpty()) {
                auto *rect = scene_->addRect(plate, QPen(Qt::NoPen), QBrush(QColor(m.bg)));
                rect->setOpacity(qBound(0.0, m.alpha, 1.0));
                rect->setZValue(11);
            }
            QFontMetricsF fm(markFont(m));
            const double padx = std::round(m.size * W * 0.45);
            const double pady = std::round(m.size * W * 0.26);
            auto *textItem = scene_->addSimpleText(m.text, markFont(m));
            textItem->setBrush(QColor(m.color));
            textItem->setPos(plate.topLeft() + QPointF(padx / 2, pady / 2));
            textItem->setZValue(12);
            if (i == selected_) {
                auto *outline = scene_->addRect(plate, QPen(QColor(m.color), 1, Qt::DashLine));
                outline->setZValue(13);
                // the resize grip, bottom right, sized in screen pixels
                const double g = 6.0 / qMax(0.05, view_->transform().m11());
                auto *grip = scene_->addRect(
                    QRectF(plate.bottomRight() - QPointF(g, g), QSizeF(g, g)),
                    QPen(QColor(m.color), 1), QBrush(QColor(m.color)));
                grip->setZValue(14);
            }
            Q_UNUSED(fm);
        }
        if (drawing_ && tool_ == Tool::Arrow && !previewTo_.isNull()) {
            auto *ghost = scene_->addLine(QLineF(arrowStart_, previewTo_),
                                          QPen(QColor(textColor_), 2, Qt::DashLine));
            ghost->setZValue(14);
        }
        update();
    }

    QString framePath_;
    QPixmap image_;
    QGraphicsScene *scene_ = nullptr;
    AnnView *view_ = nullptr;
    QPushButton *arrowBtn_ = nullptr, *textBtn_ = nullptr;
    QComboBox *fontCombo_ = nullptr;
    QLabel *toolHint_ = nullptr;
    QPushButton *textColorBtn_ = nullptr, *plateBtn_ = nullptr;
    QCheckBox *plateNone_ = nullptr;
    QPushButton *undoBtn_ = nullptr, *doneBtn_ = nullptr, *cancelBtn_ = nullptr;
    QList<AnnMark> marks_;
    Tool tool_ = Tool::Select;
    int selected_ = -1;
    bool dragging_ = false;
    bool drawing_ = false;
    int dragPart_ = 0;
    QPointF dragOffset_;
    double resizeStart_ = 0.035;
    double resizeWidth_ = 1;
    double resizeLeft_ = 0;
    QPointF arrowStart_;
    QPointF previewTo_;
    QString font_ = "hand";
    QColor textColor_{"#ff3b30"};
    QColor plateColor_{"#1b1b1f"};
    double alpha_ = 0.85;
    double size_ = 0.035;
    QString lastText_;

    bool save()
    {
        if (!sidecarPath)
            return true;
        const QString path = sidecarPath(framePath_);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QJsonObject root;
        root.insert("v", 1);
        root.insert("frame", QFileInfo(framePath_).fileName());
        QJsonArray arrows, labels;
        for (const AnnMark &m : marks_) {
            if (m.arrow) {
                QJsonObject o;
                o.insert("from", QJsonArray{m.a.x(), m.a.y()});
                o.insert("to", QJsonArray{m.b.x(), m.b.y()});
                o.insert("color", m.color.isEmpty() ? QString("#ff3b30") : m.color);
                arrows.append(o);
            } else {
                QJsonObject o;
                o.insert("text", m.text);
                o.insert("at", QJsonArray{m.a.x(), m.a.y()});
                o.insert("color", m.color);
                if (!m.bg.isEmpty()) {
                    o.insert("bg", m.bg);
                    o.insert("bg_alpha", m.alpha);
                }
                o.insert("font", m.font);
                o.insert("size", m.size);
                labels.append(o);
            }
        }
        root.insert("arrows", arrows);
        root.insert("labels", labels);
        // keep the sentence written earlier for this slide: the panel owns that field
        QFile old(path);
        if (old.open(QIODevice::ReadOnly)) {
            const QJsonObject prev = QJsonDocument::fromJson(old.readAll()).object();
            if (prev.contains("sentence"))
                root.insert("sentence", prev.value("sentence"));
            old.close();
        }
        QSaveFile fh(path);
        if (!fh.open(QIODevice::WriteOnly))
            return false;
        fh.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        return fh.commit();
    }
};


// ---- a crop for one collage cell -----------------------------------------
// The same idea as a preview crop, scoped to a card: a rectangle in fractions that the
// collage renderer applies, so the archive frame keeps its own pixels.
class CropCanvas : public QWidget
{
public:
    QPixmap image;
    QRectF sel_;                                   // fractions of the picture
    std::function<void()> onChanged;

    explicit CropCanvas(QWidget *parent = nullptr) : QWidget(parent) {}

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor("#1a1a20"));
        if (image.isNull())
            return;
        const QRectF target = fitRect();
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawPixmap(target, image, QRectF(image.rect()));
        const QRectF sel(target.x() + sel_.x() * target.width(),
                         target.y() + sel_.y() * target.height(),
                         sel_.width() * target.width(), sel_.height() * target.height());
        p.setPen(QPen(QColor("#ff3b30"), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRect(sel);
        QColor shade(0, 0, 0, 110);
        p.setBrush(shade);
        p.setPen(Qt::NoPen);
        p.drawRect(QRectF(target.topLeft(), QPointF(target.right(), sel.top())));
        p.drawRect(QRectF(QPointF(target.left(), sel.bottom()), target.bottomRight()));
        p.drawRect(QRectF(QPointF(target.left(), sel.top()), QPointF(sel.left(), sel.bottom())));
        p.drawRect(QRectF(QPointF(sel.right(), sel.top()), QPointF(target.right(), sel.bottom())));
    }
    void mousePressEvent(QMouseEvent *ev) override { press_ = ev->pos(); drag_ = true; }
    void mouseMoveEvent(QMouseEvent *ev) override
    {
        if (!drag_)
            return;
        const QRectF t = fitRect();
        if (t.width() < 8)
            return;
        QPointF a = press_, b = ev->pos();
        QRectF r(QPointF(qMin(a.x(), b.x()), qMin(a.y(), b.y())),
                 QPointF(qMax(a.x(), b.x()), qMax(a.y(), b.y())));
        r = r.intersected(t);
        sel_ = QRectF((r.x() - t.x()) / t.width(), (r.y() - t.y()) / t.height(),
                      r.width() / t.width(), r.height() / t.height());
        if (onChanged)
            onChanged();
        update();
    }
    void mouseReleaseEvent(QMouseEvent *) override { drag_ = false; }

private:
    QRectF fitRect() const
    {
        if (image.isNull())
            return QRectF();
        const double s = qMin(width() / double(image.width()), height() / double(image.height()));
        const double w = image.width() * s, h = image.height() * s;
        return QRectF((width() - w) / 2, (height() - h) / 2, w, h);
    }
    QPoint press_;
    bool drag_ = false;
};

class CropCellDialog : public QDialog
{
public:
    CropCellDialog(const QString &path, QRectF initial, QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle("Crop this cell — " + QFileInfo(path).fileName());
        resize(900, 640);
        auto *lay = new QVBoxLayout(this);
        canvas_ = new CropCanvas(this);
        canvas_->image = QPixmap(path);
        canvas_->sel_ = initial.isNull() ? QRectF(0, 0, 1, 1) : initial;
        auto *bar = new QHBoxLayout;
        auto *whole = new QPushButton("Whole slide", this);
        auto *ok = new QPushButton("Use this crop", this);
        auto *cancel = new QPushButton("Cancel", this);
        for (QPushButton *b : {whole, ok, cancel})
            b->setFixedHeight(26);
        auto *hint = new QLabel("Drag a rectangle over the slide.", this);
        hint->setStyleSheet("color: palette(mid);");
        bar->addWidget(hint, 1);
        bar->addWidget(whole, 0);
        bar->addWidget(cancel, 0);
        bar->addWidget(ok, 0);
        lay->addWidget(canvas_, 1);
        lay->addLayout(bar);
        connect(whole, &QPushButton::clicked, this, [this] {
            canvas_->sel_ = QRectF(0, 0, 1, 1);
            canvas_->update();
        });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    }
    QRectF crop() const { return canvas_->sel_; }

private:
    CropCanvas *canvas_ = nullptr;
};

// ---- the card itself, shown in the preview pane ---------------------------
class CollageView : public QWidget
{
public:
    std::function<void(int)> onPick;
    std::function<void(int)> onCrop;
    std::function<void()> onCaptions;
    std::function<void()> onNumbers;

    explicit CollageView(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(220);
        setMouseTracking(true);
    }

    void setData(const QStringList &paths, const QHash<QString, QRectF> &crops,
                 bool numbers, bool captions)
    {
        paths_ = paths;
        crops_ = crops;
        numbers_ = numbers;
        captions_ = captions;
        update();
    }
    void setFlags(bool numbers, bool captions)
    {
        numbers_ = numbers;
        captions_ = captions;
        update();
    }
    int rows() const { return paths_.size() <= 3 ? 1 : paths_.size() <= 6 ? 2 : 3; }
    int cells() const { return rows() * 3; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), palette().color(QPalette::Base));
        if (paths_.isEmpty()) {
            p.setPen(palette().color(QPalette::Mid));
            p.drawText(rect(), Qt::AlignCenter, "Choose slides to fill the card");
            return;
        }
        const int rws = rows();
        const double gap = 6;
        const double cw = (width() - gap * 4) / 3.0;
        const double ratio = firstAspect();
        const double ch = cw * ratio;
        const double top = qMax(0.0, (height() - (rws * ch + gap * (rws + 1))) / 2.0);
        for (int i = 0; i < rws * 3; ++i) {
            const QRectF cell(gap + (i % 3) * (cw + gap), top + gap + (i / 3) * (ch + gap), cw, ch);
            p.setPen(QPen(palette().color(QPalette::Mid), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(cell);
            if (i >= paths_.size())
                continue;
            const QPixmap pm = picture(paths_.at(i));
            if (pm.isNull())
                continue;
            QRectF src(pm.rect());
            if (crops_.contains(paths_.at(i))) {
                const QRectF c = crops_.value(paths_.at(i));
                src = QRectF(c.x() * pm.width(), c.y() * pm.height(),
                             c.width() * pm.width(), c.height() * pm.height());
            }
            QSizeF fit = src.size();
            fit.scale(cell.size(), Qt::KeepAspectRatio);
            const QRectF target(cell.center().x() - fit.width() / 2,
                                cell.center().y() - fit.height() / 2, fit.width(), fit.height());
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawPixmap(target, pm, src);
            if (numbers_) {
                const QString n = QString::number(i + 1);
                QFont f = font();
                f.setPixelSize(qMax(10, int(cell.width() * 0.08)));
                p.setFont(f);
                const QRectF box(cell.left() + 4, cell.top() + 4,
                                 cell.width() * 0.14 + 6, cell.height() * 0.16);
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(12, 12, 16, 210));
                p.drawRoundedRect(box, 3, 3);
                p.setPen(Qt::white);
                p.drawText(box, Qt::AlignCenter, n);
            }
            if (captions_) {
                const QString stamp = stampOf(paths_.at(i));
                if (!stamp.isEmpty()) {
                    QFont f = font();
                    f.setPixelSize(qMax(9, int(cell.width() * 0.06)));
                    p.setFont(f);
                    const QRectF box(cell.left() + 4, cell.bottom() - 20,
                                     cell.width() * 0.42 + 8, 16);
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(12, 12, 16, 200));
                    p.drawRoundedRect(box, 3, 3);
                    p.setPen(QColor(235, 235, 240));
                    p.drawText(box, Qt::AlignCenter, stamp);
                }
            }
        }
    }
    void mousePressEvent(QMouseEvent *ev) override
    {
        if (QWidget *w = childAt(ev->pos()))
            Q_UNUSED(w);
    }
    void mouseDoubleClickEvent(QMouseEvent *ev) override
    {
        const int i = cellAt(ev->pos());
        if (i >= 0 && i < paths_.size() && onCrop)
            onCrop(i);
    }
    void mouseReleaseEvent(QMouseEvent *ev) override
    {
        const int i = cellAt(ev->pos());
        if (i >= 0 && i < paths_.size() && onPick)
            onPick(i);
    }

private:
    double firstAspect() const
    {
        const QPixmap pm = picture(paths_.value(0));
        return pm.isNull() ? 0.5625 : pm.height() / double(qMax(1, pm.width()));
    }
    // Date and time, matching the renderer: a card read later needs the day as well.
    static QString stampOf(const QString &path)
    {
        const QString name = QFileInfo(path).completeBaseName();      // 20261212-180000
        const QStringList bits = name.split('-');
        if (bits.size() < 2 || bits[0].size() != 8 || bits[1].size() < 4)
            return {};
        return QString("%1-%2-%3 %4:%5")
            .arg(bits[0].left(4), bits[0].mid(4, 2), bits[0].mid(6, 2),
                 bits[1].left(2), bits[1].mid(2, 2));
    }
    QRectF cellRect(int i) const
    {
        const int rws = rows();
        const double gap = 6;
        const double cw = (width() - gap * 4) / 3.0;
        const double ch = cw * firstAspect();
        const double top = qMax(0.0, (height() - (rws * ch + gap * (rws + 1))) / 2.0);
        return QRectF(gap + (i % 3) * (cw + gap), top + gap + (i / 3) * (ch + gap), cw, ch);
    }
    int cellAt(const QPoint &pt) const
    {
        for (int i = 0; i < rows() * 3; ++i)
            if (cellRect(i).contains(pt))
                return i;
        return -1;
    }
    const QPixmap &picture(const QString &path) const
    {
        auto it = cache_.find(path);
        if (it != cache_.end())
            return it.value();
        QPixmap pm(path);
        if (!pm.isNull())
            pm = pm.scaled(360, 240, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        return cache_.insert(path, pm).value();
    }

    QStringList paths_;
    QHash<QString, QRectF> crops_;
    QComboBox *layout_ = nullptr;
    QVBoxLayout *rowsLay_ = nullptr;
    mutable QHash<QString, QPixmap> cache_;
    bool numbers_ = true;
    bool captions_ = false;
};


// ---- picking slides from a time range -------------------------------------
// The left pane shows a time and little else, so choosing slides from it is trial and
// error. This window replaces that with two steps: a range and a wall of thumbnails,
// then the document's own fields. Notes and cards share step one and part company at
// step two, because their fields and their purpose are different.
class SlidePicker : public QDialog
{
public:
    enum class Kind { Notes, Card };

    // Small surface for the probes (and for any future scripted run): the window is
    // modal, so its buttons cannot be reached by synthetic clicks reliably.
    // from/to are still accepted, since a script may think in two instants; the window
    // turns them into the date + start + duration a person actually knows.
    void setRange(const QDateTime &from, const QDateTime &to, int max)
    {
        date_->setDate(from.date());
        start_->setTime(from.time());
        const qint64 minutes = qMax(10, from.secsTo(to) / 60);
        duration_->setValue(int(qMin<qint64>(600, minutes)));
        maxFrames_->setValue(max);
        this->reloadRange();
    }
    void selectAllFrames() { setAll(true); }
    void goNext() { toStepTwo(); }
    void goCompose() { toCompose(); }
    void setLayoutChoice(int perRow)
    {
        const int i = layout_ ? layout_->findData(perRow) : -1;
        if (i >= 0)
            layout_->setCurrentIndex(i);
    }
    void setTitleText(const QString &t) { title_->setText(t); }
    void setParagraphText(const QString &t) { paragraph_->setPlainText(t); }
    void submit() { kind_ == Kind::Notes ? createNote() : createCard(); }
    int shown() const { return gallery_ ? gallery_->count() : 0; }
    QString output() const { return lastOut_; }
    int chosenCount() { return chosen().size(); }

    SlidePicker(Kind kind, QWidget *parent = nullptr) : QDialog(parent), kind_(kind)
    {
        setWindowTitle(kind == Kind::Notes ? "New note — pick slides"
                                           : "New card — pick slides");
        resize(1080, 760);
        auto *outer = new QVBoxLayout(this);
        stack_ = new QStackedWidget(this);
        outer->addWidget(stack_, 1);
        stack_->addWidget(buildRangePage());
        stack_->addWidget(kind == Kind::Notes ? buildNotePage() : buildCardPage());
        stack_->addWidget(buildComposePage());
        stack_->setCurrentIndex(0);
        reloadRange();
    }

private:
    // ---- step 1 -----------------------------------------------------------
    QWidget *buildRangePage()
    {
        auto *page = new QWidget(this);
        auto *lay = new QVBoxLayout(page);
        auto *row = new QHBoxLayout;
        date_ = new QDateEdit(QDate::currentDate(), page);
        date_->setCalendarPopup(true);
        date_->setDisplayFormat("yyyy-MM-dd");
        start_ = new QTimeEdit(QTime::currentTime().addSecs(-3600), page);
        start_->setDisplayFormat("HH:mm");
        duration_ = new QSpinBox(page);
        duration_->setRange(10, 600);
        duration_->setSingleStep(15);
        duration_->setValue(60);
        duration_->setSuffix(" min");
        maxFrames_ = new QSpinBox(page);
        maxFrames_->setRange(5, 300);
        maxFrames_->setValue(120);
        maxFrames_->setSingleStep(30);
        maxFrames_->setToolTip("How many frames to show, sampled evenly across the session. "
                               "120 covers a two-hour course at one frame a minute.");
        auto *show = new QPushButton("Show", page);
        for (QWidget *w : {static_cast<QWidget *>(date_), static_cast<QWidget *>(start_),
                           static_cast<QWidget *>(duration_), static_cast<QWidget *>(maxFrames_),
                           static_cast<QWidget *>(show)})
            w->setFixedHeight(24);

        row->addWidget(new QLabel("Date", page));
        row->addWidget(date_);
        row->addSpacing(8);
        row->addWidget(new QLabel("Start", page));
        row->addWidget(start_);
        row->addSpacing(8);
        row->addWidget(new QLabel("for", page));
        row->addWidget(duration_);
        // The presets are the shapes a session actually takes.
        auto *presets = new QHBoxLayout;
        presets->setSpacing(2);
        for (int minutes : {30, 60, 90, 120, 180}) {
            auto *b = new QPushButton(QString("%1m").arg(minutes), page);
            b->setFixedHeight(24);
            b->setFixedWidth(38);
            b->setFlat(true);
            presets->addWidget(b);
            connect(b, &QPushButton::clicked, this, [this, minutes] {
                duration_->setValue(minutes);
                reloadRange();
            });
        }
        row->addLayout(presets);
        row->addSpacing(8);
        row->addWidget(new QLabel("max frames", page));
        row->addWidget(maxFrames_);
        row->addWidget(show);
        row->addStretch(1);

        gallery_ = new QListWidget(page);
        gallery_->setViewMode(QListView::IconMode);
        gallery_->setIconSize(QSize(168, 94));
        gallery_->setGridSize(QSize(180, 128));
        gallery_->setResizeMode(QListView::Adjust);
        gallery_->setMovement(QListView::Static);
        gallery_->setSelectionMode(QAbstractItemView::NoSelection);
        gallery_->setSpacing(4);

        counter_ = new QLabel(page);
        counter_->setStyleSheet("color: palette(mid);");
        auto *allBtn = new QPushButton("All", page);
        auto *noneBtn = new QPushButton("None", page);
        auto *invertBtn = new QPushButton("Invert", page);
        auto *cancel = new QPushButton("Cancel", page);
        nextBtn_ = new QPushButton(kind_ == Kind::Notes ? "Next: sentences" : "Next: the card",
                                   page);
        for (QPushButton *b : {allBtn, noneBtn, invertBtn, cancel, nextBtn_})
            b->setFixedHeight(26);
        nextBtn_->setDefault(true);

        auto *bar = new QHBoxLayout;
        bar->addWidget(counter_, 0);
        bar->addStretch(1);
        bar->addWidget(allBtn, 0);
        bar->addWidget(noneBtn, 0);
        bar->addWidget(invertBtn, 0);
        bar->addSpacing(12);
        bar->addWidget(cancel, 0);
        bar->addWidget(nextBtn_, 0);

        lay->addLayout(row);
        lay->addWidget(gallery_, 1);
        lay->addLayout(bar);

        connect(show, &QPushButton::clicked, this, [this] { reloadRange(); });
        connect(allBtn, &QPushButton::clicked, this, [this] { setAll(true); });
        connect(noneBtn, &QPushButton::clicked, this, [this] { setAll(false); });
        connect(invertBtn, &QPushButton::clicked, this, [this] {
            for (int i = 0; i < gallery_->count(); ++i) {
                auto *it = gallery_->item(i);
                it->setCheckState(it->checkState() == Qt::Checked ? Qt::Unchecked
                                                                  : Qt::Checked);
            }
            updateCounter();
        });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(nextBtn_, &QPushButton::clicked, this, [this] { toStepTwo(); });
        connect(gallery_, &QListWidget::itemChanged, this, [this] { updateCounter(); });
        return page;
    }

    QDateTime rangeFrom() const { return QDateTime(date_->date(), start_->time()); }
    QDateTime rangeTo() const { return rangeFrom().addSecs(60 * duration_->value()); }

    void reloadRange()
    {
        gallery_->clear();
        const QDateTime from = rangeFrom();
        const QDateTime to = rangeTo();
        if (to <= from) {
            counter_->setText("the session has no length");
            return;
        }
        // Days, not a day: a course that runs 23:45 to 00:35 spans two folders.
        QList<QPair<qint64, QString>> found;
        for (QDate d = from.date(); d <= to.date(); d = d.addDays(1)) {
            const QString dir = framesDir() + "/" + d.toString("yyyy-MM-dd");
            const auto files = QDir(dir).entryInfoList({"*.jpg"}, QDir::Files, QDir::Name);
            if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                fprintf(stderr, "picker day %s: dir=%s files=%d\n",
                        qPrintable(d.toString("yyyy-MM-dd")), qPrintable(dir), int(files.size()));
            for (const auto &fi : files) {
                const QDateTime stamp = QDateTime::fromString(fi.completeBaseName(),
                                                              "yyyyMMdd-HHmmss");
                if (!stamp.isValid()) {
                    if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                        fprintf(stderr, "picker bad name %s\n", qPrintable(fi.fileName()));
                    continue;
                }
                const qint64 epoch = stamp.toSecsSinceEpoch();
                if (epoch < from.toSecsSinceEpoch() || epoch > to.toSecsSinceEpoch()) {
                    if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                        fprintf(stderr, "picker skip %s (%lld) from=%lld to=%lld\n",
                                qPrintable(fi.fileName()), (long long)epoch,
                                (long long)from.toSecsSinceEpoch(),
                                (long long)to.toSecsSinceEpoch());
                    continue;
                }
                found << qMakePair(epoch, fi.absoluteFilePath());
            }
        }
        std::sort(found.begin(), found.end(),
                  [](const auto &a, const auto &b) { return a.first < b.first; });
        total_ = found.size();
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "picker: %s %s -> %s %s, %d frames across %d days\n",
                    qPrintable(from.toString("yyyy-MM-dd HH:mm")), "",
                    qPrintable(to.toString("yyyy-MM-dd HH:mm")), "",
                    int(found.size()), from.date().daysTo(to.date()) + 1);
        const int want = maxFrames_->value();
        QList<QPair<qint64, QString>> shown = found;
        if (found.size() > want) {                     // sample evenly, keep both ends
            shown.clear();
            for (int i = 0; i < want; ++i) {
                const int idx = want == 1 ? 0
                                          : qRound(i * (found.size() - 1) / double(want - 1));
                shown << found.at(idx);
            }
        }
        QElapsedTimer clock;
        clock.start();
        for (const auto &f : shown) {
            auto *it = new QListWidgetItem(gallery_);
            const QDateTime dt = QDateTime::fromSecsSinceEpoch(f.first);
            it->setText(dt.toString("HH:mm"));
            it->setData(Qt::UserRole, f.second);
            it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
            it->setCheckState(Qt::Unchecked);
            // Decode at the size shown. A 1600 px JPEG costs 4-20 ms to decode and a
            // wall of 120 of them is a visible stall; a scaled read costs a fifth of that.
            QImageReader reader(f.second);
            reader.setAutoTransform(true);
            const QSize full = reader.size();
            if (full.isValid())
                reader.setScaledSize(full.scaled(336, 188, Qt::KeepAspectRatio));  // 2x for hidpi
            const QImage scaled = reader.read();
            if (!scaled.isNull())
                it->setIcon(QIcon(QPixmap::fromImage(scaled)));
            it->setToolTip(dt.toString("yyyy-MM-dd HH:mm"));
        }
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "picker gallery: %d items in %lld ms\n", int(shown.size()),
                    (long long)clock.elapsed());
        updateCounter();
    }

    void setAll(bool on)
    {
        for (int i = 0; i < gallery_->count(); ++i)
            gallery_->item(i)->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        updateCounter();
    }

    void updateCounter()
    {
        int checked = 0;
        for (int i = 0; i < gallery_->count(); ++i)
            if (gallery_->item(i)->checkState() == Qt::Checked)
                ++checked;
        counter_->setText(QString("%1 frames in range · showing %2 · %3 chosen")
                              .arg(total_)
                              .arg(gallery_->count())
                              .arg(checked));
        if (nextBtn_)
            nextBtn_->setEnabled(checked > 0);
    }

    QStringList chosen() const
    {
        QStringList out;
        for (int i = 0; i < gallery_->count(); ++i) {
            auto *it = gallery_->item(i);
            if (it->checkState() == Qt::Checked)
                out << it->data(Qt::UserRole).toString();
        }
        return out;
    }

    // ---- step 2: notes ----------------------------------------------------
    QWidget *buildNotePage()
    {
        auto *page = new QWidget(this);
        auto *lay = new QVBoxLayout(page);
        title_ = new QLineEdit(page);
        title_->setPlaceholderText("Title — it names the page");
        title_->setFixedHeight(26);
        paragraph_ = new QPlainTextEdit(page);
        paragraph_->setPlaceholderText("The paragraph that opens the page");
        paragraph_->setFixedHeight(84);
        auto *head = new QHBoxLayout;
        head->addWidget(new QLabel("Title", page));
        head->addWidget(title_, 1);

        auto *scroll = new QScrollArea(page);
        scroll->setWidgetResizable(true);
        auto *sheet = new QWidget(scroll);
        sentencesLay_ = new QVBoxLayout(sheet);
        sentencesLay_->setContentsMargins(0, 0, 0, 0);
        sentencesLay_->setSpacing(4);
        sentencesLay_->addStretch(1);
        scroll->setWidget(sheet);

        auto *back = new QPushButton("Back", page);
        auto *cancel = new QPushButton("Cancel", page);
        auto *make = new QPushButton("Next: compose", page);
        for (QPushButton *b : {back, cancel, make})
            b->setFixedHeight(26);
        make->setDefault(true);
        auto *bar = new QHBoxLayout;
        bar->addStretch(1);
        bar->addWidget(back, 0);
        bar->addWidget(cancel, 0);
        bar->addWidget(make, 0);

        lay->addLayout(head);
        lay->addWidget(new QLabel("Opening paragraph", page));
        lay->addWidget(paragraph_);
        lay->addWidget(new QLabel("One sentence per slide", page));
        lay->addWidget(scroll, 1);
        lay->addLayout(bar);

        connect(back, &QPushButton::clicked, this, [this] { stack_->setCurrentIndex(0); });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(make, &QPushButton::clicked, this, [this] { toCompose(); });
        return page;
    }


    // ---- step 3: composing --------------------------------------------------
    // A course slide is made for a phone, so two or three of them sit comfortably side
    // by side with one paragraph underneath. The composer groups the chosen slides into
    // rows and gives each row its words.
    QWidget *buildComposePage()
    {
        auto *page = new QWidget(this);
        auto *lay = new QVBoxLayout(page);
        if (kind_ == Kind::Card) {
            // A card's composer is its preview: the grid as it will be drawn, with the
            // two switches that change what is printed in the corners.
            preview_ = new CollageView(page);
            preview_->setMinimumHeight(320);
            numbers_ = new QCheckBox("slide numbers", page);
            numbers_->setChecked(true);
            captions_ = new QCheckBox("date and time", page);
            auto *switches = new QHBoxLayout;
            switches->addWidget(numbers_, 0);
            switches->addWidget(captions_, 0);
            switches->addStretch(1);
            auto *back = new QPushButton("Back", page);
            auto *cancel = new QPushButton("Cancel", page);
            auto *make = new QPushButton("Create collage", page);
            for (QPushButton *b : {back, cancel, make})
                b->setFixedHeight(26);
            make->setDefault(true);
            auto *bar = new QHBoxLayout;
            bar->addStretch(1);
            bar->addWidget(back, 0);
            bar->addWidget(cancel, 0);
            bar->addWidget(make, 0);
            lay->addWidget(new QLabel("The card as it will be drawn", page));
            lay->addWidget(preview_, 1);
            lay->addLayout(switches);
            lay->addLayout(bar);
            connect(numbers_, &QCheckBox::toggled, this, [this] { refreshPreview(); });
            connect(captions_, &QCheckBox::toggled, this, [this] { refreshPreview(); });
            connect(back, &QPushButton::clicked, this, [this] { stack_->setCurrentIndex(1); });
            connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
            connect(make, &QPushButton::clicked, this, [this] { createCard(); });
            return page;
        }
        auto *top = new QHBoxLayout;
        layout_ = new QComboBox(page);
        addComboItem(layout_, "1 per row", 1);
        addComboItem(layout_, "2 per row", 2);
        addComboItem(layout_, "3 per row", 3);
        layout_->setCurrentIndex(0);
        layout_->setFixedHeight(24);
        top->addWidget(new QLabel("Slides", page));
        top->addWidget(layout_, 0);
        top->addStretch(1);

        auto *scroll = new QScrollArea(page);
        scroll->setWidgetResizable(true);
        auto *sheet = new QWidget(scroll);
        rowsLay_ = new QVBoxLayout(sheet);
        rowsLay_->setContentsMargins(0, 0, 0, 0);
        rowsLay_->setSpacing(8);
        rowsLay_->addStretch(1);
        scroll->setWidget(sheet);

        auto *back = new QPushButton("Back", page);
        auto *cancel = new QPushButton("Cancel", page);
        auto *make = new QPushButton(kind_ == Kind::Notes ? "Create note" : "Create collage", page);
        for (QPushButton *b : {back, cancel, make})
            b->setFixedHeight(26);
        make->setDefault(true);
        auto *bar = new QHBoxLayout;
        bar->addStretch(1);
        bar->addWidget(back, 0);
        bar->addWidget(cancel, 0);
        bar->addWidget(make, 0);

        lay->addLayout(top);
        lay->addWidget(scroll, 1);
        lay->addLayout(bar);
        connect(layout_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int) { buildRows(); });
        connect(back, &QPushButton::clicked, this, [this] { stack_->setCurrentIndex(1); });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(make, &QPushButton::clicked, this, [this] {
            kind_ == Kind::Notes ? createNote() : createCard();
        });
        return page;
    }

    // The row list is rebuilt from the step-2 order, keeping any text already written.
    void buildRows()
    {
        if (!rowsLay_)
            return;
        QList<QString> carried;
        for (auto *e : findChildren<QLineEdit *>())
            if (e->property("dlRow").toBool())
                carried << e->text();
        while (QLayoutItem *item = rowsLay_->takeAt(0)) {
            if (item->widget())
                item->widget()->deleteLater();
            delete item;
        }
        const int per = qMax(1, layout_->currentData().toInt());
        QStringList order = orderedFrames();
        int rowIndex = 0;
        for (int i = 0; i < order.size(); i += per) {
            const QStringList group = order.mid(i, per);
            auto *row = new QWidget(this);
            auto *l = new QVBoxLayout(row);
            l->setContentsMargins(0, 0, 0, 0);
            l->setSpacing(4);
            auto *thumbs = new QHBoxLayout;
            thumbs->setSpacing(4);
            for (const QString &path : group) {
                auto *t = new QLabel(row);
                t->setFixedSize(per == 1 ? 160 : per == 2 ? 148 : 120,
                                per == 1 ? 90 : per == 2 ? 83 : 68);
                t->setStyleSheet("border: 1px solid palette(mid);");
                QPixmap pm(path);
                if (!pm.isNull())
                    t->setPixmap(pm.scaled(t->size(), Qt::KeepAspectRatio,
                                           Qt::SmoothTransformation));
                thumbs->addWidget(t, 0);
            }
            thumbs->addStretch(1);
            auto *text = new QLineEdit(row);
            text->setPlaceholderText("The words under this row");
            text->setStyleSheet("QLineEdit { border: 1px solid palette(mid); "
                                "border-radius: 4px; padding: 2px 6px; }");
            text->setFixedHeight(24);
            text->setProperty("dlRow", true);
            if (rowIndex < carried.size())
                text->setText(carried.at(rowIndex));
            l->addLayout(thumbs);
            l->addWidget(text);
            rowsLay_->addWidget(row);
            ++rowIndex;
        }
        rowsLay_->addStretch(1);
    }

    QStringList orderedFrames() const
    {
        QStringList out;
        for (int i = 0; i < sentencesLay_->count(); ++i) {
            auto *row = sentencesLay_->itemAt(i) ? sentencesLay_->itemAt(i)->widget() : nullptr;
            if (!row)
                continue;
            auto *field = row->findChild<QLineEdit *>();
            if (field)
                out << field->property("dlFrame").toString();
        }
        return out;
    }

    QString sentenceFor(const QString &path) const
    {
        for (int i = 0; i < sentencesLay_->count(); ++i) {
            auto *row = sentencesLay_->itemAt(i) ? sentencesLay_->itemAt(i)->widget() : nullptr;
            if (!row)
                continue;
            auto *field = row->findChild<QLineEdit *>();
            if (field && field->property("dlFrame").toString() == path)
                return field->text().trimmed();
        }
        return {};
    }

    // ---- step 2: card -----------------------------------------------------
    QWidget *buildCardPage()
    {
        auto *page = new QWidget(this);
        auto *lay = new QVBoxLayout(page);
        title_ = new QLineEdit(page);
        title_->setPlaceholderText("Name this card — it becomes the file name");
        title_->setFixedHeight(26);
        paragraph_ = new QPlainTextEdit(page);
        paragraph_->setPlaceholderText("A paragraph for the whole card — printed below it");
        paragraph_->setFixedHeight(110);

        auto *back = new QPushButton("Back", page);
        auto *cancel = new QPushButton("Cancel", page);
        auto *next = new QPushButton("Next: compose", page);
        for (QPushButton *b : {back, cancel, next})
            b->setFixedHeight(26);
        next->setDefault(true);
        auto *bar = new QHBoxLayout;
        bar->addStretch(1);
        bar->addWidget(back, 0);
        bar->addWidget(cancel, 0);
        bar->addWidget(next, 0);

        lay->addWidget(new QLabel("Name", page));
        lay->addWidget(title_);
        lay->addWidget(new QLabel("Paragraph printed under the card", page));
        lay->addWidget(paragraph_);
        lay->addStretch(1);
        lay->addLayout(bar);

        connect(back, &QPushButton::clicked, this, [this] { stack_->setCurrentIndex(0); });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(next, &QPushButton::clicked, this, [this] { toCompose(); });
        return page;
    }


    void loadThumb(QLabel *label, const QString &path)
    {
        QPixmap pm(path);
        if (pm.isNull())
            return;
        if (crops_.contains(path)) {
            const QRectF c = crops_.value(path);
            pm = pm.copy(QRectF(c.x() * pm.width(), c.y() * pm.height(),
                                c.width() * pm.width(), c.height() * pm.height()).toRect());
        }
        label->setPixmap(pm.scaled(label->size(), Qt::KeepAspectRatio,
                                   Qt::SmoothTransformation));
    }

    // Order is the order of the rows: moving a row is moving the slide on the page.
    void moveRow(QWidget *row, int delta)
    {
        int at = -1;
        for (int i = 0; i < sentencesLay_->count(); ++i)
            if (sentencesLay_->itemAt(i)->widget() == row)
                at = i;
        if (at < 0)
            return;
        int to = at + delta;
        while (to >= 0 && to < sentencesLay_->count()
               && !sentencesLay_->itemAt(to)->widget())
            to += delta;
        if (to < 0 || to >= sentencesLay_->count() || !sentencesLay_->itemAt(to)->widget())
            return;
        QLayoutItem *item = sentencesLay_->takeAt(at);
        sentencesLay_->insertWidget(to, item->widget());
        delete item;
    }

    void refreshPreview()
    {
        if (preview_)
            preview_->setData(chosen(), {}, numbers_->isChecked(), captions_->isChecked());
    }

    void toStepTwo()
    {
        const QStringList picked = chosen();
        if (picked.isEmpty())
            return;
        if (kind_ == Kind::Notes) {
            // One row per slide, in the order they will appear on the page.
            while (QLayoutItem *item = sentencesLay_->takeAt(0)) {
                if (item->widget())
                    item->widget()->deleteLater();
                delete item;
            }
            for (const QString &path : picked) {
                auto *row = new QWidget(this);
                auto *l = new QHBoxLayout(row);
                l->setContentsMargins(0, 2, 0, 2);
                l->setSpacing(6);
                const QString name = QFileInfo(path).completeBaseName();
                const QString time = name.section('-', -1).left(4);
                auto *tag = new QLabel(time.left(2) + ":" + time.mid(2, 2), row);
                tag->setFixedWidth(44);
                tag->setStyleSheet("color: palette(mid);");
                // The slide itself: writing a sentence about it without seeing it is guesswork.
                auto *thumb = new QLabel(row);
                thumb->setFixedSize(128, 72);
                thumb->setProperty("dlFrame", path);
                thumb->setStyleSheet("border: 1px solid palette(mid);");
                thumb->setScaledContents(false);
                loadThumb(thumb, path);
                auto *field = new QLineEdit(row);
                field->setPlaceholderText("What this slide shows, in one sentence");
                field->setStyleSheet("QLineEdit { border: 1px solid palette(mid); "
                                     "border-radius: 4px; padding: 2px 6px; }");
                field->setFixedHeight(24);
                field->setProperty("dlFrame", path);
                auto *up = new QPushButton(QString::fromUtf8("↑"), row);
                auto *down = new QPushButton(QString::fromUtf8("↓"), row);
                auto *crop = new QPushButton("Crop", row);
                auto *mark = new QPushButton("Annotate", row);
                for (QPushButton *b : {up, down, crop, mark}) {
                    b->setFixedHeight(24);
                    b->setFixedWidth(b == crop ? 56 : b == mark ? 82 : 28);
                }
                up->setToolTip("Move this slide earlier");
                down->setToolTip("Move this slide later");
                crop->setToolTip("Trim this slide for the page (the archive frame stays whole)");
                mark->setToolTip("Arrow or text on this slide");
                l->addWidget(tag);
                l->addWidget(thumb);
                l->addWidget(field, 1);
                l->addWidget(up);
                l->addWidget(down);
                l->addWidget(crop);
                l->addWidget(mark);
                sentencesLay_->addWidget(row);

                connect(up, &QPushButton::clicked, this, [this, row] { moveRow(row, -1); });
                connect(down, &QPushButton::clicked, this, [this, row] { moveRow(row, +1); });
                connect(crop, &QPushButton::clicked, this, [this, row, path, thumb] {
                    CropCellDialog dlg(path, crops_.value(path), this);
                    if (dlg.exec() != QDialog::Accepted)
                        return;
                    const QRectF r = dlg.crop();
                    if (r.width() > 0.98 && r.height() > 0.98)
                        crops_.remove(path);
                    else
                        crops_.insert(path, r);
                    loadThumb(thumb, path);
                });
                connect(mark, &QPushButton::clicked, this, [this, path, thumb] {
                    auto *w = new AnnotateWindow(path, this);
                    w->sidecarPath = [](const QString &f) {
                        return notesDir() + "/annotations/" + QFileInfo(f).completeBaseName()
                               + ".json";
                    };
                    w->loadExisting();
                    w->setAttribute(Qt::WA_DeleteOnClose);
                    connect(w, &QObject::destroyed, this,
                            [this, thumb, path] { loadThumb(thumb, path); });
                    w->show();
                    w->raise();
                });
            }
            sentencesLay_->addStretch(1);
        } else {
            refreshPreview();
        }
        stack_->setCurrentIndex(1);
        title_->setFocus();
    }

    void toCompose()
    {
        if (kind_ == Kind::Card) {
            refreshPreview();
            stack_->setCurrentIndex(2);
            return;
        }
        buildRows();
        // default each row's words from the sentences already written for its slides
        const int per = qMax(1, layout_->currentData().toInt());
        const QStringList order = orderedFrames();
        int r = 0;
        for (int i = 0; i < order.size(); i += per, ++r) {
            QStringList words;
            for (const QString &path : order.mid(i, per)) {
                const QString s = sentenceFor(path);
                if (!s.isEmpty())
                    words << s;
            }
            if (r < rowsLay_->count() && rowsLay_->itemAt(r)->widget()) {
                if (auto *e = rowsLay_->itemAt(r)->widget()->findChild<QLineEdit *>())
                    if (e->text().isEmpty())
                        e->setText(words.join(" "));
            }
        }
        stack_->setCurrentIndex(2);
    }

    QString manifestPath(const QString &name) const
    {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(dir);
        return dir + "/" + name;
    }

    bool writeJson(const QString &path, const QJsonObject &obj) const
    {
        QSaveFile fh(path);
        if (!fh.open(QIODevice::WriteOnly))
            return false;
        fh.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        return fh.commit();
    }

    void createNote()
    {
        const QString title = title_->text().trimmed();
        if (title.isEmpty()) {
            QMessageBox::information(this, "New note", "Give the page a title first.");
            title_->setFocus();
            return;
        }
        QJsonObject man;
        man.insert("title", title);
        man.insert("out", notesDir());
        man.insert("annotations", notesDir() + "/annotations");
        man.insert("link_style", configValue("note_link_style", "wiki"));
        man.insert("copy_mode", configValue("note_copy_mode", "downscaled"));
        man.insert("max_width", configInt("note_max_width", 1280));
        man.insert("quality", configInt("note_quality", 75));
        const QString para = paragraph_->toPlainText().trimmed();
        if (!para.isEmpty())
            man.insert("paragraph", para);
        QJsonArray slides;
        for (int i = 0; i < sentencesLay_->count(); ++i) {
            auto *row = sentencesLay_->itemAt(i)->widget();
            if (!row)
                continue;
            auto *field = row->findChild<QLineEdit *>();
            if (!field)
                continue;
            QJsonObject s;
            const QString frame = field->property("dlFrame").toString();
            s.insert("frame", frame);
            if (crops_.contains(frame)) {
                const QRectF r = crops_.value(frame);
                s.insert("crop", QJsonArray{r.x(), r.y(), r.width(), r.height()});
            }
            const QString sentence = field->text().trimmed();
            if (!sentence.isEmpty())
                s.insert("sentence", sentence);
            slides.append(s);
        }
        man.insert("slides", slides);
        // The composer's grouping travels with the page: a row of one, two or three
        // images, and the words that sit under that row.
        const int per = qMax(1, layout_ ? layout_->currentData().toInt() : 1);
        man.insert("layout", per);
        QJsonArray rowsArr;
        const QStringList order = orderedFrames();
        int rowNo = 0;
        for (int i = 0; i < order.size(); i += per, ++rowNo) {
            QJsonObject r;
            QJsonArray shots;
            for (const QString &f : order.mid(i, per))
                shots.append(f);
            r.insert("slides", shots);
            if (rowNo < rowsLay_->count()) {
                auto *w = rowsLay_->itemAt(rowNo) ? rowsLay_->itemAt(rowNo)->widget() : nullptr;
                if (auto *e = w ? w->findChild<QLineEdit *>() : nullptr)
                    if (!e->text().trimmed().isEmpty())
                        r.insert("text", e->text().trimmed());
            }
            rowsArr.append(r);
        }
        man.insert("rows", rowsArr);
        const QString path = manifestPath("picker-note.json");
        if (!writeJson(path, man)) {
            QMessageBox::warning(this, "New note", "The manifest could not be written.");
            return;
        }
        QProcess proc;
        proc.start("daylapse-index", {"bundle", "--manifest", path});
        if (!proc.waitForFinished(60000) || proc.exitCode() != 0) {
            QMessageBox::warning(this, "New note",
                                 QString::fromUtf8(proc.readAllStandardError()).trimmed());
            return;
        }
        lastOut_ = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        accept();
    }

    void createCard()
    {
        const QString title = title_->text().trimmed();
        if (title.isEmpty()) {
            QMessageBox::information(this, "New card", "Name the card first.");
            title_->setFocus();
            return;
        }
        QJsonObject man;
        man.insert("v", 1);
        man.insert("title", title);
        man.insert("day", date_->date().toString("yyyy-MM-dd"));
        man.insert("grid", "auto");
        man.insert("width", configInt("collage_width", 2400));
        man.insert("quality", configInt("collage_quality", 88));
        man.insert("numbers", numbers_->isChecked());
        man.insert("captions", captions_->isChecked());
        man.insert("out", collagesDir());
        const QString para = paragraph_->toPlainText().trimmed();
        if (!para.isEmpty())
            man.insert("paragraph", para);
        QJsonArray cells;
        for (const QString &path : chosen()) {
            QJsonObject c;
            c.insert("frame", path);
            cells.append(c);
        }
        man.insert("cells", cells);
        const QString path = manifestPath("picker-card.json");
        if (!writeJson(path, man)) {
            QMessageBox::warning(this, "New card", "The manifest could not be written.");
            return;
        }
        QProcess proc;
        proc.start("daylapse-index", {"collage-card", "--manifest", path});
        if (!proc.waitForFinished(60000) || proc.exitCode() != 0) {
            QMessageBox::warning(this, "New card",
                                 QString::fromUtf8(proc.readAllStandardError()).trimmed());
            return;
        }
        lastOut_ = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        accept();
    }

    Kind kind_;
    QStackedWidget *stack_ = nullptr;
    QDateEdit *date_ = nullptr;
    QTimeEdit *start_ = nullptr;
    QSpinBox *duration_ = nullptr;
    QSpinBox *maxFrames_ = nullptr;
    QListWidget *gallery_ = nullptr;
    QLabel *counter_ = nullptr;
    QPushButton *nextBtn_ = nullptr;
    QLineEdit *title_ = nullptr;
    QPlainTextEdit *paragraph_ = nullptr;
    QVBoxLayout *sentencesLay_ = nullptr;
    QCheckBox *numbers_ = nullptr;
    QCheckBox *captions_ = nullptr;
    CollageView *preview_ = nullptr;
    int total_ = 0;
    QString lastOut_;
    QHash<QString, QRectF> crops_;
    QComboBox *layout_ = nullptr;
    QVBoxLayout *rowsLay_ = nullptr;
};


// ---- export ---------------------------------------------------------------
// A note or a card as a file you can hand to someone: markdown as it stands, a single
// self-contained HTML page, or a PDF printed from that page by the browser on this
// machine. The panel only chooses a source and a shape; the indexer does the work.
class ExportDialog : public QDialog
{
public:
    explicit ExportDialog(QWidget *parent = nullptr) : QDialog(parent)
    {
        setWindowTitle("Export");
        resize(680, 520);
        auto *lay = new QVBoxLayout(this);
        auto *hint = new QLabel("Pick a note or a card, then a shape.", this);
        hint->setStyleSheet("color: palette(mid);");
        list_ = new QListWidget(this);
        list_->setAlternatingRowColors(true);

        // Notes first (newest first), then cards: both are documents worth handing on.
        QList<QFileInfo> docs;
        const QString notes = notesDir();
        QDirIterator nit(notes, {"*.md"}, QDir::Files, QDirIterator::Subdirectories);
        while (nit.hasNext()) {
            const QFileInfo fi(nit.next());
            if (!fi.fileName().startsWith("."))
                docs << fi;
        }
        QDirIterator cit(collagesDir(), {"*.json"}, QDir::Files);
        while (cit.hasNext())
            docs << QFileInfo(cit.next());
        std::sort(docs.begin(), docs.end(), [](const QFileInfo &a, const QFileInfo &b) {
            return a.lastModified() > b.lastModified();
        });
        for (const QFileInfo &fi : docs) {
            auto *it = new QListWidgetItem(list_);
            const bool card = fi.suffix() == "json";
            it->setText(QString("%1  %2").arg(card ? "card " : "note ", fi.completeBaseName()));
            it->setData(Qt::UserRole, fi.absoluteFilePath());
            it->setToolTip(fi.absoluteFilePath());
        }
        if (list_->count())
            list_->setCurrentRow(0);

        auto *shapes = new QHBoxLayout;
        auto *pdf = new QRadioButton("PDF", this);
        auto *html = new QRadioButton("HTML (one file)", this);
        auto *md = new QRadioButton("Markdown", this);
        pdf->setChecked(true);
        shapes->addWidget(new QLabel("As", this));
        shapes->addWidget(pdf);
        shapes->addWidget(html);
        shapes->addWidget(md);
        shapes->addStretch(1);

        dest_ = new QLabel(this);
        dest_->setStyleSheet("color: palette(mid);");
        dest_->setWordWrap(true);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        auto *go = new QPushButton("Export", this);
        go->setDefault(true);
        buttons->addButton(go, QDialogButtonBox::AcceptRole);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(go, &QPushButton::clicked, this, [this, pdf, html] { run(pdf->isChecked(),
                                                                      html->isChecked()); });
        connect(list_, &QListWidget::currentRowChanged, this, [this, pdf] { suggestName(); });
        connect(pdf, &QRadioButton::toggled, this, [this] { suggestName(); });

        lay->addWidget(hint);
        lay->addWidget(list_, 1);
        lay->addLayout(shapes);
        lay->addWidget(dest_);
        lay->addWidget(buttons);
        suggestName();
    }

    QString output() const { return out_; }

private:
    void shapeName(bool pdf, bool html) const
    {
        Q_UNUSED(pdf);
        Q_UNUSED(html);
    }

    QString target(bool pdf, bool html) const
    {
        auto *it = list_->currentItem();
        if (!it)
            return {};
        const QFileInfo fi(it->data(Qt::UserRole).toString());
        const QString ext = pdf ? "pdf" : html ? "html" : "md";
        return fi.absolutePath() + "/" + fi.completeBaseName() + "." + ext;
    }

    void suggestName()
    {
        // The chosen shape needs a radio to read; ask the checked siblings.
        bool pdf = true, html = false;
        for (auto *b : findChildren<QRadioButton *>()) {
            if (b->isChecked()) {
                pdf = b->text().startsWith("PDF");
                html = b->text().startsWith("HTML");
            }
        }
        const QString t = target(pdf, html);
        dest_->setText(t.isEmpty() ? "choose a document" : "will write  " + t);
    }

    void run(bool pdf, bool html)
    {
        auto *it = list_->currentItem();
        if (!it) {
            QMessageBox::information(this, "Export", "Choose a note or a card first.");
            return;
        }
        const QString src = it->data(Qt::UserRole).toString();
        const QString out = target(pdf, html);
        const QString fmt = pdf ? "pdf" : html ? "html" : "md";
        QProcess proc;
        proc.start("daylapse-index", {"export-doc", "--source", src, "--format", fmt,
                                      "--out", out});
        if (!proc.waitForFinished(180000)) {
            QMessageBox::warning(this, "Export", "The exporter did not answer.");
            return;
        }
        if (proc.exitCode() != 0) {
            QMessageBox::warning(this, "Export",
                                 QString::fromUtf8(proc.readAllStandardError()).trimmed());
            return;
        }
        out_ = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        accept();
    }

    QListWidget *list_ = nullptr;
    QLabel *dest_ = nullptr;
    QString out_;
};

class MainWindow : public QMainWindow
{
public:
    enum class Pane { Frames, Collages };

    MainWindow()
    {
        setWindowTitle("daylapse");
        setWindowIcon(stateIcon(State::Stopped));
        resize(1120, 760);

        auto *central = new QWidget(this);
        auto *outer = new QVBoxLayout(central);
        outer->setContentsMargins(16, 16, 16, 12);
        outer->setSpacing(10);

        // ---- status + controls -------------------------------------------------
        // ---- one control row ----------------------------------------------------
        // Three rows of chrome used to sit above the panes: status, transport,
        // folders. They carry eight controls between them, so they fit on one
        // line if the state text is allowed to shrink and the path becomes an icon.

        // ---- menus: intent lives here, one action per row -------------------
        auto *menus = menuBar();
        QMenu *fileMenu = menus->addMenu("&File");
        fileMenu->addAction("Open archive folder", this, [this] { openPath(mediaRoot()); });
        fileMenu->addAction("Export…", this, [this] {
            ExportDialog dlg(this);
            if (dlg.exec() == QDialog::Accepted && !dlg.output().isEmpty()) {
                statusBar()->showMessage("exported: " + dlg.output(), 12000);
                logEvent("export " + QFileInfo(dlg.output()).fileName());
            }
        }, QKeySequence("Ctrl+E"));
        fileMenu->addAction("Open notes folder", this, [this] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(notesDir()));
        });
        fileMenu->addSeparator();
        fileMenu->addAction("Quit", this, [] { QApplication::quit(); }, QKeySequence::Quit);

        QMenu *editMenu = menus->addMenu("&Edit");
        // One menu for making things, so a third document type later has an obvious home.
        QMenu *createMenu = menus->addMenu("&Create");
        createMenu->addAction("Note…", this, [this] {
            SlidePicker picker(SlidePicker::Kind::Notes, this);
            if (picker.exec() == QDialog::Accepted && !picker.output().isEmpty()) {
                statusBar()->showMessage("note written: " + picker.output(), 12000);
                logEvent("note " + QFileInfo(picker.output()).fileName());
            }
        }, QKeySequence("Ctrl+N"));
        createMenu->addAction("Card…", this, [this] {
            SlidePicker picker(SlidePicker::Kind::Card, this);
            if (picker.exec() == QDialog::Accepted && !picker.output().isEmpty()) {
                statusBar()->showMessage("collage written: " + picker.output(), 12000);
                logEvent("collage " + QFileInfo(picker.output()).fileName());
            }
        }, QKeySequence("Ctrl+Shift+N"));

        editMenu->addAction("Crop frame…", this, [this] {
            if (preview_->path().isEmpty()) {
                statusBar()->showMessage("pick a frame first", 4000);
                return;
            }
            cropBtn_->setChecked(true);          // shows the crop bar over the preview
        }, QKeySequence("Ctrl+K"));
        editMenu->addAction("Delete frames…", this, [this] {
            editBtn_->setChecked(!editBtn_->isChecked());
        });
        editMenu->addSeparator();
        editMenu->addAction("Clear selection", this, [this] { clearSet(); });
        editMenu->addSeparator();
        editMenu->addAction("Settings…", this, [this] { openSettings(); }, QKeySequence("Ctrl+,"));

        QMenu *captureMenu = menus->addMenu("&Capture");
        captureMenu->addAction("Start", this, [this] { resumeOrStart(); });
        captureMenu->addAction("Pause", this, [this] { pause(); });
        captureMenu->addAction("Stop", this, [this] { stop(); });

        QMenu *viewMenu = menus->addMenu("&View");
        menuFramesAct_ = viewMenu->addAction("Frames", this, [this] { setPane(Pane::Frames); });
        menuFramesAct_->setCheckable(true);
        menuCollagesAct_ = viewMenu->addAction("Collages", this,
                                              [this] { setPane(Pane::Collages); });
        menuCollagesAct_->setCheckable(true);
        viewMenu->addAction("Tasks", this, [this] { showTasks(); });
        viewMenu->addSeparator();
        viewMenu->addAction("Zoom fit", this, [this] { openZoom("fit"); });
        viewMenu->addAction("Zoom in", this, [this] { openZoom("in"); });
        viewMenu->addAction("Zoom out", this, [this] { openZoom("out"); });

        QMenu *helpMenu = menus->addMenu("&Help");
        helpMenu->addAction("Keyboard shortcuts", this, [this] { showShortcuts(); });
        helpMenu->addAction("About daylapse", this, [this] {
            QMessageBox::about(this, "daylapse",
                               "Screen capture, notes and cards.<br><br>"
                               "Frames are captured every few seconds, indexed, and can be "
                               "turned into a note or a card of chosen slides.");
        });

        // The button bar is gone: capture, panes, tasks, interval and width all have
        // menu entries and Settings. The date selector is the one control that has to
        // stay visible, so it moves down into the find row.
        // dayCombo_ is created here and placed in the find row, below.
        dayCombo_ = new QComboBox(this);
        dayCombo_->setToolTip("Day to view");
        dayCombo_->setMinimumContentsLength(10);
        // The date sat hard against the combo's frame. A stylesheet on the combo
        // either loses the style's chevron or draws a second frame inside the first,
        // so the inset is made in the text itself, below: the native control keeps

        // ---- find row ------------------------------------------------------------
        // The path is gone: the folder icon stands in for it and carries the path in
        // its tooltip. That left room to align the search box with the icon.
        auto *searchRow = new QHBoxLayout;
        searchRow->setSpacing(6);
        struct RowProbe { QHBoxLayout *l; const char *name; };
        static RowProbe *probeSearch;
        // The label and the folder icon sit in a box as wide as the frames column,
        // so the search field starts exactly where the preview pane starts.
        searchLeft_ = new QWidget(this);
        auto *leftLay = new QHBoxLayout(searchLeft_);
        leftLay->setContentsMargins(0, 0, 10, 0);
        leftLay->setSpacing(6);
        leftLay->addWidget(dayCombo_, 0, Qt::AlignVCenter);   // the day you are looking at
        leftLay->addStretch(1);
        searchRow->addWidget(searchLeft_, 0);

        searchEdit_ = new QLineEdit(this);
        searchEdit_->setPlaceholderText("when did I…   course, document, site (Ctrl+F)");
        searchEdit_->setClearButtonEnabled(false);
        searchEdit_->setFixedHeight(26);
        // Without an edge the field is indistinguishable from the empty row, and the
        // Search button sits at the far right where it cannot hint at the boundary.
        searchEdit_->setStyleSheet(
            "QLineEdit {"
            "  border: 1px solid palette(mid);"
            "  border-radius: 4px;"
            "  padding: 1px 7px;"
            "  background: palette(base);"
            "}"
            "QLineEdit:focus { border-color: palette(highlight); }");
        searchBtn_ = new QPushButton(QIcon::fromTheme("edit-find"), "Search", this);
        searchBtn_->setEnabled(false);
        searchBtn_->setFixedHeight(24);
        clearBtn_ = new QPushButton("Back to day", this);
        clearBtn_->setVisible(false);
        clearBtn_->setFixedHeight(24);
        searchHint_ = new QLabel(this);
        {
            QPalette pal = searchHint_->palette();
            QColor c = pal.color(QPalette::WindowText);
            c.setAlphaF(0.72);
            pal.setColor(QPalette::WindowText, c);
            searchHint_->setPalette(pal);
        }
        searchRow->addWidget(searchEdit_, 1);
        searchRow->addWidget(searchBtn_);
        searchRow->addWidget(clearBtn_);
        searchRow->addWidget(searchHint_, 0);
        outer->addLayout(searchRow);

        // ---- frames + preview --------------------------------------------------
        auto *split = new QSplitter(Qt::Horizontal, this);

        auto *framesBox = new QWidget(this);
        auto *framesLay = new QVBoxLayout(framesBox);
        // Clear of the splitter on the right: rows used to run into its edge.
        framesLay->setContentsMargins(0, 0, 10, 0);
        framesTitle_ = new QLabel("Frames today", this);
        framesTitle_->setStyleSheet("font-weight: 600;");
        filterAll_ = new QPushButton("All", this);
        filterNotes_ = new QPushButton("✎ Edited", this);
        for (QPushButton *b : {filterAll_, filterNotes_}) {
            b->setCheckable(true);
            b->setFlat(true);
            b->setFixedHeight(22);
        }
        // Fixed widths and an ignored-size title: the min width of this row used to
        // grow with the "· N annotated" suffix, which made the whole column jump
        // when the filter changed.
        filterAll_->setFixedWidth(58);
        filterNotes_->setFixedWidth(82);
        framesTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        framesTitle_->setMinimumWidth(0);
        filterAll_->setChecked(true);
        auto *filterRow = new QHBoxLayout;
        filterRow->setContentsMargins(0, 0, 0, 0);
        filterRow->setSpacing(4);
        filterRow->addWidget(framesTitle_, 1);
        filterRow->addWidget(filterAll_, 0);
        filterRow->addWidget(filterNotes_, 0);
        editBtn_ = new QPushButton("Edit", this);
        editBtn_->setCheckable(true);
        editBtn_->setFixedHeight(22);
        editBtn_->setFixedWidth(46);
        editBtn_->setToolTip("Select frames and delete them — moved to a trash folder, "
                             "or removed for good when it is something that must not stay");
        filterRow->addWidget(editBtn_, 0);
        framesLay->addLayout(filterRow);

        // Actions for the selection, shown only while Edit is on.
        editRow_ = new QWidget(this);
        auto *editLay = new QHBoxLayout(editRow_);
        editLay->setContentsMargins(0, 0, 0, 0);
        editLay->setSpacing(4);
        editCount_ = new QLabel("nothing selected", editRow_);
        editCount_->setStyleSheet("color: palette(mid);");
        editAllBtn_ = new QPushButton("Select all", editRow_);
        editInvertBtn_ = new QPushButton("Invert", editRow_);
        editDeleteBtn_ = new QPushButton("Delete", editRow_);
        editCancelBtn_ = new QPushButton("Done", editRow_);
        for (QPushButton *b : {editAllBtn_, editInvertBtn_, editDeleteBtn_, editCancelBtn_}) {
            b->setFixedHeight(24);
            b->setStyleSheet(cueStyle());
        }
        editDeleteBtn_->setEnabled(false);
        editLay->addWidget(editCount_, 1);
        editLay->addWidget(editAllBtn_, 0);
        editLay->addWidget(editInvertBtn_, 0);
        editLay->addWidget(editDeleteBtn_, 0);
        editLay->addWidget(editCancelBtn_, 0);
        editRow_->setVisible(false);
        framesLay->addWidget(editRow_);
        framesList_ = new QListWidget(this);
        framesList_->setAlternatingRowColors(true);
        framesList_->setUniformItemSizes(true);
        framesList_->setWordWrap(true);        // search results carry a second line
        // Without this the pane widens to fit the longest row, and toggling
        // All / Notes made the column jump under the pointer.
        // Extended: Shift+Up/Down extends a run, Ctrl toggles single rows. Arrow
        // walking of the day is unchanged for a plain up/down.
        framesList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        framesList_->installEventFilter(this);
        framesList_->viewport()->installEventFilter(this);
        framesList_->setResizeMode(QListView::Fixed);
        framesList_->setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);
        framesList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        framesList_->setToolTip("Up and down arrows walk through the day; "
                                "double-click opens the file");
        framesLay->addWidget(framesList_, 1);
        // A collage is an artifact that goes stale when the day fills up; rebuilding
        // belongs on the row, not on a separate button nobody would find.
        framesList_->setContextMenuPolicy(Qt::CustomContextMenu);
        // The column keeps its width against content changes (the list never sizes
        // itself), and the handle drags in both directions: a long annotation needs
        // more room than 470 px, and the preview is what pays for it.
        framesBox->setMinimumWidth(kFramesMin);
        framesBox->setMaximumWidth(kFramesMax);
        split->addWidget(framesBox);

        auto *previewBox = new QWidget(this);
        auto *previewLay = new QVBoxLayout(previewBox);
        // The pane starts on the splitter's edge line; without a margin the word
        // "Preview" sat on top of it.
        previewLay->setContentsMargins(8, 8, 8, 6);
        previewLay->setSpacing(6);
        auto *previewTitle = new QLabel("Preview", this);
        previewTitle->setStyleSheet("font-weight: 600;");
        preview_ = new FramePreview(this);

        auto *previewHead = previewHeadLay_ = new QHBoxLayout;
        previewHead->setContentsMargins(0, 0, 0, 0);
        previewHead->setSpacing(4);
        previewHead->addWidget(previewTitle, 0, Qt::AlignVCenter);
        previewHead->addStretch(1);

        // Transport, centred between the title and the zoom controls: step back,
        // play/pause, step forward, then the speed it runs at.
        prevBtn_ = new QPushButton(QIcon::fromTheme("media-skip-backward"), QString(), this);
        prevBtn_->setToolTip("Previous frame");
        playBtn_ = new QPushButton(QIcon::fromTheme("media-playback-start"), QString(), this);
        playBtn_->setToolTip("Play the day like a movie");
        // Reverse play: the same glyph, turned around. There is no 'play backwards'
        // icon in the theme, so the forward one is mirrored.
        revBtn_ = new QPushButton(flippedIcon("media-playback-start"), QString(), this);
        revBtn_->setToolTip("Play the day backwards");
        nextBtn_ = new QPushButton(QIcon::fromTheme("media-skip-forward"), QString(), this);
        nextBtn_->setToolTip("Next frame");
        // A combo, not a cycling button: getting from 8 fps to 1 by pressing a button
        // five times is the kind of small tax that makes a control feel hostile.
        speedCombo_ = new QComboBox(this);
        for (double f : {1.0, 2.0, 4.0, 8.0, 16.0})
            // Two spaces, as in the day selector: padding-left is ignored for a combo's
            // label box under Breeze, and styling the whole control loses its chevron.
            addComboItem(speedCombo_, QString("%1 fps").arg(f, 0, 'g', 2), f);
        speedCombo_->setCurrentIndex(0);          // 1 fps: the pace a person can follow
        speedCombo_->setToolTip("Playback speed, in frames per second");
        speedCombo_->setMinimumContentsLength(5);
        speedCombo_->setFixedHeight(22);
        for (QPushButton *b : {prevBtn_, revBtn_, playBtn_, nextBtn_}) {
            b->setFixedHeight(22);
            b->setStyleSheet(cueStyle());
            previewHead->addWidget(b, 0, Qt::AlignVCenter);
        }
        prevBtn_->setFixedWidth(28);
        revBtn_->setFixedWidth(28);
        playBtn_->setFixedWidth(30);
        nextBtn_->setFixedWidth(28);
        speedCombo_->setFixedWidth(76);
        previewHead->addWidget(speedCombo_, 0, Qt::AlignVCenter);
        previewHead->addStretch(1);
        auto *zoomOutBtn = new QPushButton(QString::fromUtf8("\u2212"), this);
        zoomOutBtn->setToolTip("Zoom out (Ctrl+wheel on the image)");
        auto *zoomFitBtn = new QPushButton("Fit", this);
        zoomFitBtn->setToolTip("Fit the frame to the pane");
        cropBtn_ = new QPushButton(QIcon::fromTheme("transform-crop"), QString(), this);
        cropBtn_->setCheckable(true);
        cropBtn_->setFixedHeight(22);
        cropBtn_->setFixedWidth(28);
        cropBtn_->setStyleSheet(cueStyle());
        cropBtn_->setToolTip("Crop: drag a rectangle over the frame, then Save or Save+");
        previewHead->addWidget(cropBtn_, 0, Qt::AlignVCenter);

        auto *zoomInBtn = new QPushButton("+", this);
        zoomInBtn->setToolTip("Zoom in (Ctrl+wheel on the image)");
        for (QPushButton *b : {zoomOutBtn, zoomFitBtn, zoomInBtn}) {
            b->setFixedHeight(22);
            b->setStyleSheet(cueStyle());
            previewHead->addWidget(b, 0, Qt::AlignVCenter);
        }
        zoomOutBtn->setFixedWidth(26);
        zoomInBtn->setFixedWidth(26);
        previewLay->addLayout(previewHead);
        previewLay->addWidget(preview_, 1);
        previewLay_ = previewLay;

        // The selected set, in the order the page will use. Hidden while a single
        // frame is being read, so the pane looks exactly as it did before.
        film_ = new FilmStrip(this);
        film_->setVisible(false);
        previewLay->addWidget(film_);
        film_->onPick = [this](const QString &path) {
            for (int i = 0; i < framesList_->count(); ++i) {
                if (framesList_->item(i)->data(Qt::UserRole).toString() == path) {
                    moveCurrentOnly(i);      // preview this cell, keep the set
                    break;
                }
            }
        };
        film_->onCurrent = [this] { syncSlideRow(); };
        film_->onRemove = [this](const QString &path) {
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (it->data(Qt::UserRole).toString() == path) {
                    it->setSelected(false);
                    break;
                }
            }
            updateSelectionUi();
        };

        cropRow_ = new QWidget(this);
        auto *cropLay = new QHBoxLayout(cropRow_);
        cropLay->setContentsMargins(0, 0, 0, 0);
        cropLay->setSpacing(4);
        cropInfo_ = new QLabel("Drag a rectangle over the frame", cropRow_);
        cropInfo_->setStyleSheet("color: palette(mid);");
        saveCropBtn_ = new QPushButton("Save", cropRow_);
        saveCopyBtn_ = new QPushButton("Save+", cropRow_);
        cancelCropBtn_ = new QPushButton("Cancel", cropRow_);
        for (QPushButton *b : {saveCropBtn_, saveCopyBtn_, cancelCropBtn_}) {
            b->setFixedHeight(24);
            b->setStyleSheet(cueStyle());
        }
        saveCropBtn_->setToolTip("Replace this frame with the cropped image");
        saveCopyBtn_->setToolTip("Keep this frame and add the crop as a new frame right after it");
        cropLay->addWidget(cropInfo_, 1);
        cropLay->addWidget(saveCropBtn_, 0);
        cropLay->addWidget(saveCopyBtn_, 0);
        cropLay->addWidget(cancelCropBtn_, 0);
        cropRow_->setVisible(false);
        previewLay->addWidget(cropRow_);

        noteRow_ = new QWidget(this);
        auto *noteLay = new QHBoxLayout(noteRow_);
        noteLay->setContentsMargins(0, 0, 0, 0);
        noteLay->setSpacing(4);
        clearSetBtn_ = new QPushButton("Clear", noteRow_);
        clearSetBtn_->setFixedHeight(24);
        clearSetBtn_->setFlat(true);
        clearSetBtn_->setToolTip("Close this set and go back to single frames (or press Esc)");
        noteTitle_ = new QLineEdit(noteRow_);
        noteTitle_->setPlaceholderText("Title for this set of frames");
        noteTitle_->setFixedHeight(24);
        suggestBtn_ = new QPushButton("Suggest (beta)", noteRow_);
        suggestBtn_->setFixedHeight(24);
        suggestBtn_->setStyleSheet(cueStyle());
        suggestBtn_->setToolTip("Pick a spread of frames from this day using the collage's "
                                "selection, then edit the set by hand");
        createNoteBtn_ = new QPushButton("Create note", noteRow_);
        createNoteBtn_->setFixedHeight(24);
        createNoteBtn_->setStyleSheet(cueStyle());
        createNoteBtn_->setEnabled(false);
        createNoteBtn_->setToolTip("Write a markdown page with these frames and their copies");
        noteLay->addWidget(clearSetBtn_, 0);
        noteLay->addWidget(noteTitle_, 1);
        noteLay->addWidget(suggestBtn_, 0);
        noteLay->addWidget(createNoteBtn_, 0);
        noteRow_->setVisible(false);
        previewLay->addWidget(noteRow_);

        // One sentence per slide, under the strip: the picture gets a cue for later,
        // and the note gets prose in the reader's own words.
        slideRow_ = new QWidget(this);
        auto *slideLay = new QHBoxLayout(slideRow_);
        slideLay->setContentsMargins(0, 0, 0, 0);
        slideLay->setSpacing(6);
        slideLabel_ = new QLabel("Slide 1 of 2", slideRow_);
        slideLabel_->setStyleSheet("color: palette(mid);");
        slideSentence_ = new QLineEdit(slideRow_);
        slideSentence_->setFixedHeight(24);
        slideSentence_->setPlaceholderText(
            "One sentence for this slide — it lands under the picture in the note");
        annotateBtn_ = new QPushButton("Annotate…", slideRow_);
        annotateBtn_->setFixedHeight(24);
        annotateBtn_->setStyleSheet(cueStyle());
        annotateBtn_->setToolTip("Arrow or text on this slide (A)");
        paragraphBtn_ = new QPushButton("Paragraph…", slideRow_);
        paragraphBtn_->setFixedHeight(24);
        paragraphBtn_->setStyleSheet(cueStyle());
        paragraphBtn_->setToolTip("The paragraph that opens the note");
        slideLay->addWidget(slideLabel_, 0);
        slideLay->addWidget(slideSentence_, 1);
        slideLay->addWidget(annotateBtn_, 0);
        slideLay->addWidget(paragraphBtn_, 0);
        slideRow_->setVisible(false);
        previewLay->addWidget(slideRow_);


        connect(cropBtn_, &QPushButton::toggled, this, [this](bool on) {
            preview_->setCropMode(on);
            cropRow_->setVisible(on);
            updateCropInfo();
        });
        connect(saveCropBtn_, &QPushButton::clicked, this, [this] { saveCrop(false); });
        connect(saveCopyBtn_, &QPushButton::clicked, this, [this] { saveCrop(true); });
        connect(cancelCropBtn_, &QPushButton::clicked, this, [this] { cropBtn_->setChecked(false); });
        preview_->onCropChanged = [this] { updateCropInfo(); };

        connect(noteTitle_, &QLineEdit::textChanged, this, [this](const QString &t) {
            createNoteBtn_->setEnabled(!t.trimmed().isEmpty() && film_->paths().size() >= 2);
        });
        connect(createNoteBtn_, &QPushButton::clicked, this, [this] { createNote(); });
        connect(clearSetBtn_, &QPushButton::clicked, this, [this] { clearSet(); });
        connect(annotateBtn_, &QPushButton::clicked, this, [this] { annotateCurrent(); });
        connect(paragraphBtn_, &QPushButton::clicked, this, [this] { editParagraph(); });
        connect(slideSentence_, &QLineEdit::textEdited, this, [this](const QString &t) {
            if (updatingSlide_)
                return;
            const QString path = film_->paths().value(film_->current());
            if (path.isEmpty())
                return;
            sentences_.insert(path, t);
            saveSentence(path, t);
        });
        connect(suggestBtn_, &QPushButton::clicked, this, [this] { suggestFrames(); });

        connect(prevBtn_, &QPushButton::clicked, this, [this] { stepFrame(-1); });
        connect(nextBtn_, &QPushButton::clicked, this, [this] { stepFrame(1); });
        connect(playBtn_, &QPushButton::clicked, this, [this] { togglePlayback(1); });
        connect(revBtn_, &QPushButton::clicked, this, [this] { togglePlayback(-1); });
        connect(speedCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this](int i) {
                    setPlayFps(speedCombo_->itemData(i).toDouble());
                });

        playTimer_ = new QTimer(this);
        playTimer_->setInterval(int(1000 / playFps_));
        connect(playTimer_, &QTimer::timeout, this, [this] {
            if (!stepFrame(playDir_))
                stopPlayback();     // the day ran out, either way
        });

        connect(zoomInBtn, &QPushButton::clicked, this, [this] {
            preview_->setZoom(preview_->zoom() * 1.25);
            statusBar()->showMessage(QString("preview %1%").arg(int(qRound(preview_->zoom() * 100))), 2000);
        });
        connect(zoomOutBtn, &QPushButton::clicked, this, [this] {
            preview_->setZoom(preview_->zoom() / 1.25);
            statusBar()->showMessage(QString("preview %1%").arg(int(qRound(preview_->zoom() * 100))), 2000);
        });
        connect(zoomFitBtn, &QPushButton::clicked, this, [this] {
            preview_->setZoom(1.0);
            statusBar()->showMessage("preview fitted", 2000);
        });

        // There is no separate note box: the row's own text carries the words,
        // a long sentence or a "- [ ] task", and the preview keeps the height.
        split->addWidget(previewBox);
        previewBox->setMinimumWidth(320);
        split->setChildrenCollapsible(false);
        // 4 px: the handle only needs to be findable, and a thick grey bar between
        // two panes reads as a border rather than a grip.
        split->setHandleWidth(4);
        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);       // extra width goes to the preview
        split_ = split;
        connect(split, &QSplitter::splitterMoved, this, [this](int pos, int) {
            if (!split_ || applyingSplit_)
                return;
            const int w = split_->sizes().value(0);
            if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                fprintf(stderr, "splitter moved: pos=%d frames=%d\n", pos, w);
            syncSearchLeft();
            if (w >= kFramesMin)
                storeFramesWidth(w);
        });
        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);
        split->setSizes({360, 740});
        outer->addWidget(split, 1);

        // ---- ribbon -------------------------------------------------------------
        // Two lanes on one time axis: what was captured above, what was planned
        // or remembered below. Both scroll together across a fortnight of days.
        auto *ribbonBar = new QHBoxLayout;
        timelineTitle_ = new QLabel("Today", this);
        timelineTitle_->setStyleSheet("font-weight: 600;");
        ribbonBar->addWidget(timelineTitle_, 1);
        hoverLabel_ = new QLabel(this);
        hoverLabel_->setStyleSheet("color: palette(mid);");
        hoverLabel_->setMinimumWidth(110);
        ribbonBar->addWidget(hoverLabel_, 0);
        auto *todayBtn = new QPushButton("Today", this);
        auto *fitBtn = new QPushButton("Fit day", this);
        auto *outBtn = new QPushButton("−", this);
        auto *inBtn = new QPushButton("+", this);
        for (QPushButton *b : {todayBtn, fitBtn, outBtn, inBtn}) {
            // A flat word in a strip reads as a label. A hairline border is the
            // cheapest cue that this is something you can press.
            b->setFlat(false);
            b->setFixedHeight(22);
            b->setMinimumWidth(b == outBtn || b == inBtn ? 26 : 0);
            b->setStyleSheet(cueStyle());
            ribbonBar->addWidget(b, 0);
        }
        todayBtn->setToolTip("Today, 00:00 to 24:00 across the window");
        fitBtn->setToolTip("Fit one day into the width, or go back to 60 px per hour");
        outBtn->setToolTip("Zoom out (Ctrl+wheel over the ribbon)");
        inBtn->setToolTip("Zoom in");
        outer->addLayout(ribbonBar);

        dayHeader_ = new DayStripHeader(this);
        outer->addWidget(dayHeader_);

        ribbonScroll_ = new QScrollArea(this);
        ribbonScroll_->setWidgetResizable(false);
        ribbonScroll_->setFrameShape(QFrame::NoFrame);
        ribbonScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        ribbonScroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        ribbonScroll_->setFixedHeight(kRibbonH + 16);
        ribbon_ = new Ribbon(ribbonScroll_);
        ribbonScroll_->setWidget(ribbon_);
        outer->addWidget(ribbonScroll_);

        connect(todayBtn, &QPushButton::clicked, this, [this] { goToday(); });
        connect(fitBtn, &QPushButton::clicked, this, [this] { toggleFitDay(); });
        connect(outBtn, &QPushButton::clicked, this, [this] { zoomBy(-1); });
        connect(inBtn, &QPushButton::clicked, this, [this] { zoomBy(+1); });
        connect(ribbonScroll_->horizontalScrollBar(), &QScrollBar::valueChanged, this,
                [this](int v) { dayHeader_->setOffset(v); });
        ribbon_->onHover = [this](qint64 start, qint64 end) {
            if (start <= 0) {
                hoverLabel_->clear();
                return;
            }
            hoverLabel_->setText(
                QString("%1–%2")
                    .arg(QDateTime::fromSecsSinceEpoch(start).toString("HH:mm"),
                         QDateTime::fromSecsSinceEpoch(end).toString("HH:mm")));
        };
        ribbon_->onSeek = [this](qint64 t) { seekTo(t); };
        ribbon_->onSlotClick = [this](const QString &day, qint64 s, qint64 e) {
            openSlotEditor(day, s, e, -1, QString());
        };
        ribbon_->onSlotOpen = [this](int id) { editSlot(id); };
        ribbon_->onSlotState = [this](int id, const QString &state) { setSlotState(id, state); };
        ribbon_->onSlotShift = [this](int id, int minutes) { shiftSlot(id, minutes); };
        ribbon_->onSlotDelete = [this](int id) { deleteSlot(id); };
        ribbon_->onSlotNew = [this](const QString &day, qint64 s, qint64 e) {
            openSlotEditor(day, s, e, -1, QString());
        };
        ribbon_->onScrollBy = [this](int px) {
            auto *bar = ribbonScroll_->horizontalScrollBar();
            bar->setValue(bar->value() + px);
        };
        ribbon_->onZoom = [this](int dir) { zoomBy(dir); };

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
        actFrames_ = menu->addAction(QIcon::fromTheme("folder-open"), "Open archive folder");
        actNotesDir_ = menu->addAction("Notes folder…");
        actTasks_ = menu->addAction(QIcon::fromTheme("view-task"), "Tasks");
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
                    else if (cmd == "clear") clearSearch();
                    else if (cmd == "tasks") showTasks();
                    else if (cmd == "collage") showCollage();
                    else if (cmd.startsWith("speed\t")) setPlayFps(cmd.mid(6).toDouble());
                    // Drives the combo the way a pick does: setCurrentIndex emits the
                    // same currentIndexChanged a user's choice emits.
                    else if (cmd.startsWith("speed-index\t"))
                        speedCombo_->setCurrentIndex(cmd.mid(12).toInt());
                    else if (cmd.startsWith("play\t")) startPlayback(cmd.mid(5).toInt() < 0 ? -1 : 1);
                    else if (cmd == "pause") stopPlayback();
                    else if (cmd.startsWith("filter\t")) {
                        const QString which = cmd.mid(QString("filter\t").size()).trimmed();
                        filterMode_ = (which == "notes") ? 1 : 0;
                        filterAll_->setChecked(filterMode_ == 0);
                        filterNotes_->setChecked(filterMode_ == 1);
                        applyFilter();
                    }
                    else if (cmd.startsWith("slot-select\t")) {
                        selectSlotAt(cmd.mid(QString("slot-select\t").size()));
                    }
                    else if (cmd.startsWith("slot-state\t")) {
                        setSlotStateAt(cmd.mid(QString("slot-state\t").size()));
                    }
                    else if (cmd.startsWith("label\t")) {
                        renameCurrent(cmd.mid(QString("label\t").size()));
                    }
                    else if (cmd.startsWith("frames-select\t")) {
                        const QStringList times = cmd.mid(14).split(",", Qt::SkipEmptyParts);
                        framesList_->clearSelection();
                        for (int i = 0; i < framesList_->count(); ++i) {
                            auto *it = framesList_->item(i);
                            const QString text = it->text().trimmed();
                            for (const QString &t : times)
                                if (text.startsWith(t.trimmed()))
                                    it->setSelected(true);
                        }
                        updateSelectionUi();
                    }
                    else if (cmd.startsWith("note-title\t")) {
                        noteTitle_->setText(cmd.mid(11));
                        updateSelectionUi();
                    }
                    else if (cmd == "note-create") createNote();
                    else if (cmd.startsWith("film-move\t")) film_->moveCurrent(cmd.mid(10).toInt());
                    else if (cmd == "focus-list") framesList_->setFocus();
                    else if (cmd.startsWith("crop-mode\t")) cropBtn_->setChecked(cmd.mid(10).toInt() != 0);
                    else if (cmd.startsWith("crop-rect\t")) {
                        const QStringList p = cmd.mid(10).split(",");
                        if (p.size() == 4)
                            preview_->setSelectionRect(QRect(p[0].toInt(), p[1].toInt(),
                                                             p[2].toInt(), p[3].toInt()));
                    }
                    else if (cmd.startsWith("crop-save\t")) saveCrop(cmd.mid(10) == "copy");
                    else if (cmd.startsWith("edit-mode\t")) editBtn_->setChecked(cmd.mid(10).toInt() != 0);
                    // Probes for the annotate window and the sentence field: a modal
                    // dialog and a focused line edit are both awkward to drive with
                    // synthetic clicks, so the same calls are reachable from a shell.
                    else if (cmd.startsWith("sentence\t")) {
                        const QString t = cmd.mid(9);
                        const QString p = film_->paths().value(film_->current());
                        if (!p.isEmpty()) {
                            sentences_.insert(p, t);
                            saveSentence(p, t);
                            syncSlideRow();
                        }
                    }
                    else if (cmd.startsWith("paragraph\t")) {
                        noteParagraph_ = cmd.mid(10).trimmed();
                        if (paragraphBtn_)
                            paragraphBtn_->setText(noteParagraph_.isEmpty() ? "Paragraph…"
                                                                           : "Paragraph \u2022");
                    }
                    else if (cmd == "annotate-open") annotateCurrent();
                    else if (cmd == "settings-open") openSettings();
                    else if (cmd == "export-open") {
                        ExportDialog dlg(this);
                        dlg.exec();
                    }
                    else if (cmd.startsWith("export-doc\t")) {
                        const QStringList f = cmd.mid(11).split("|");
                        if (f.size() >= 2) {
                            QProcess proc;
                            QStringList args{"export-doc", "--source", f[0], "--format", f[1]};
                            if (f.size() > 2 && !f[2].isEmpty())
                                args << "--out" << f[2];
                            proc.start("daylapse-index", args);
                            proc.waitForFinished(180000);
                            statusBar()->showMessage(
                                proc.exitCode() == 0
                                    ? "exported: "
                                          + QString::fromUtf8(proc.readAllStandardOutput()).trimmed()
                                    : "export failed: "
                                          + QString::fromUtf8(proc.readAllStandardError()).trimmed(),
                                12000);
                        }
                    }
                    else if (cmd.startsWith("picker\t")) {
                        auto *pk = new SlidePicker(
                            cmd.mid(7) == "card" ? SlidePicker::Kind::Card
                                                 : SlidePicker::Kind::Notes, this);
                        pk->setAttribute(Qt::WA_DeleteOnClose);
                        picker_ = pk;
                        pk->show();
                    }
                    else if (cmd.startsWith("picker-range\t") && picker_) {
                        const QStringList f = cmd.mid(13).split(",");
                        if (f.size() >= 5)
                            picker_->setRange(
                                QDateTime(QDate::fromString(f[0], "yyyy-MM-dd"),
                                          QTime::fromString(f[1], "HH:mm")),
                                QDateTime(QDate::fromString(f[2], "yyyy-MM-dd"),
                                          QTime::fromString(f[3], "HH:mm")),
                                f[4].toInt());
                    }
                    else if (cmd == "picker-all" && picker_) picker_->selectAllFrames();
                    else if (cmd == "picker-next" && picker_) picker_->goNext();
                    else if (cmd == "picker-compose" && picker_) picker_->goCompose();
                    else if (cmd.startsWith("picker-layout\t") && picker_)
                        picker_->setLayoutChoice(cmd.mid(14).toInt());
                    else if (cmd.startsWith("picker-title\t") && picker_)
                        picker_->setTitleText(cmd.mid(13));
                    else if (cmd.startsWith("picker-paragraph\t") && picker_)
                        picker_->setParagraphText(cmd.mid(17));
                    else if (cmd == "picker-create" && picker_) picker_->submit();
                    else if (cmd.startsWith("annotate-style\t") && annotateWin_) {
                        const QStringList f = cmd.mid(15).split(",");
                        annotateWin_->setStyle(f.value(0), f.value(1), f.value(2),
                                               f.size() > 3 ? f[3].toDouble() : 0.0);
                    }
                    else if (cmd.startsWith("annotate-arrow\t") && annotateWin_) {
                        const QStringList f = cmd.mid(15).split(",");
                        if (f.size() >= 4) {
                            // the probe speaks in fractions; the window works in pixels
                            const QSize sz = annotateWin_->imageSize();
                            annotateWin_->addArrow(
                                QPointF(f[0].toDouble() * sz.width(), f[1].toDouble() * sz.height()),
                                QPointF(f[2].toDouble() * sz.width(), f[3].toDouble() * sz.height()));
                        }
                    }
                    else if (cmd.startsWith("annotate-text\t") && annotateWin_) {
                        const QString rest = cmd.mid(14);
                        const int c1 = rest.indexOf(',');
                        const int c2 = rest.indexOf(',', c1 + 1);
                        if (c1 > 0 && c2 > c1) {
                            const QSize sz = annotateWin_->imageSize();
                            annotateWin_->addLabel(rest.mid(c2 + 1),
                                                   QPointF(rest.left(c1).toDouble() * sz.width(),
                                                           rest.mid(c1 + 1, c2 - c1 - 1).toDouble()
                                                               * sz.height()));
                        }
                    }
                    else if (cmd == "annotate-save" && annotateWin_) annotateWin_->saveNow();
                    else if (cmd.startsWith("edit-delete\t"))
                        deleteSelectedFramesNow(cmd.mid(12) == "purge");
                    else if (cmd.startsWith("crop-drag\t")) {
                        const QStringList p = cmd.mid(10).split(",");
                        if (p.size() == 4)
                            preview_->probeCropDrag(QPoint(p[0].toInt(), p[1].toInt()),
                                                    QPoint(p[2].toInt(), p[3].toInt()));
                    }
                    // Drives the width combo the way a pick does: setCurrentIndex emits
                    // the signal a user's choice emits.
                    else if (cmd.startsWith("width-index\t"))
                        statusBar()->showMessage("width now lives in Settings", 4000);
                    else if (cmd == "film-state") {
                        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                            for (int i = 0; i < film_->paths().size(); ++i)
                                fprintf(stderr, "film %d: %s\n", i + 1,
                                        qPrintable(film_->paths().at(i)));
                    }
                    else if (cmd.startsWith("notes-dir\t")) {
                        setConfigValue("notes_dir", cmd.mid(10));
                        statusBar()->showMessage("notes folder: " + notesDir(), 6000);
                    }
                    else if (cmd == "label-edit") {
                        if (auto *it = framesList_->currentItem())
                            startLabelEdit(it);
                    }
                    else if (cmd.startsWith("preview-drag\t")) {
                        probePreviewDrag(cmd.mid(QString("preview-drag\t").size()));
                    }
                    else if (cmd.startsWith("ribbon-click\t")) {
                        probeRibbon(cmd.mid(QString("ribbon-click\t").size()), false);
                    }
                    else if (cmd.startsWith("ribbon-dclick\t")) {
                        probeRibbon(cmd.mid(QString("ribbon-dclick\t").size()), true);
                    }
                    else if (cmd.startsWith("frames-width\t")) {
                        setFramesWidth(cmd.mid(QString("frames-width\t").size()).trimmed().toInt());
                    }
                    else if (cmd.startsWith("day\t")) {
                        openDay(cmd.mid(QString("day\t").size()));
                    }
                    else if (cmd.startsWith("pane\t")) {
                        openPane(cmd.mid(QString("pane\t").size()).trimmed());
                    }
                    else if (cmd.startsWith("zoom\t")) {
                        openZoom(cmd.mid(QString("zoom\t").size()).trimmed());
                    }
                    else if (cmd.startsWith("slot\t")) {
                        openSlotFromSpec(cmd.mid(QString("slot\t").size()));
                    }
                    else if (cmd.startsWith("note\t")) {
                        // "note" and "label" are the same thing now: the text after
                        // the row's time. Kept as an alias so old hotkeys work.
                        renameCurrent(cmd.mid(QString("note\t").size()));
                    }
                    else if (cmd.startsWith("search\t")) {
                        searchEdit_->setText(cmd.mid(QString("search\t").size()));
                        runSearch();
                        showWindow();
                    }
                };
                connect(s, &QLocalSocket::readyRead, s, [apply, s] { apply(s->readAll()); });
                if (s->waitForReadyRead(200))
                    apply(s->readAll());
                connect(s, &QLocalSocket::disconnected, s, &QLocalSocket::deleteLater);
            }
        });

        // ---- wiring ------------------------------------------------------------
        connect(actStart_, &QAction::triggered, this, [this] { resumeOrStart(); });
        connect(actPause_, &QAction::triggered, this, [this] { pause(); });
        connect(actStop_, &QAction::triggered, this, [this] { stop(); });
        connect(actFrames_, &QAction::triggered, this, [this] { openPath(mediaRoot()); });
        connect(actNotesDir_, &QAction::triggered, this, [this] {
            const QString dir = QFileDialog::getExistingDirectory(
                this, "Where should notes and their images go?", notesDir());
            if (!dir.isEmpty()) {
                setConfigValue("notes_dir", dir);
                statusBar()->showMessage("notes folder: " + notesDir(), 6000);
            }
        });
        connect(actTasks_, &QAction::triggered, this, [this] { showTasks(); });
        connect(framesList_, &QWidget::customContextMenuRequested, this, [this](const QPoint &p) {
            if (pane_ != Pane::Collages)
                return;
            auto *it = framesList_->itemAt(p);
            if (!it)
                return;
            const QString day = it->data(Qt::UserRole + 1).toString();
            QMenu menu(this);
            auto *rebuild = menu.addAction("Rebuild this collage");
            auto *open = menu.addAction("Open the image");
            open->setEnabled(QFileInfo::exists(it->data(Qt::UserRole).toString()));
            auto *clear = menu.addAction("Clear the day summary");
            clear->setEnabled(!collageSummary_.value(day).isEmpty());
            QAction *chosen = menu.exec(framesList_->viewport()->mapToGlobal(p));
            if (chosen == rebuild) {
                statusBar()->showMessage(QString("rebuilding %1…").arg(day));
                run(QString("daylapse collage %1").arg(day), 60000);
                collageCount_ = -1;
                refreshCollages();
            } else if (chosen == open) {
                openPath(it->data(Qt::UserRole).toString());
            } else if (chosen == clear) {
                run(QString("daylapse note --day %1 --text \"\"").arg(day), 6000);
                collageDbMtime_ = QDateTime();
                refreshCollages();
            }
        });
        connect(framesList_, &QListWidget::itemSelectionChanged, this, [this] { updateSelectionUi(); });
        connect(framesList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *it) {
            if (!editMode_ || syncingEdit_)
                return;
            syncingEdit_ = true;
            const bool on = it->checkState() == Qt::Checked;
            it->setSelected(on);
            syncingEdit_ = false;
            updateEditRow();
        });
        connect(editBtn_, &QPushButton::toggled, this, [this](bool on) { setEditMode(on); });
        connect(editCancelBtn_, &QPushButton::clicked, this, [this] { editBtn_->setChecked(false); });
        connect(editAllBtn_, &QPushButton::clicked, this, [this] {
            for (int i = 0; i < framesList_->count(); ++i)
                editSetChecked(i, true);
            updateEditRow();
        });
        connect(editInvertBtn_, &QPushButton::clicked, this, [this] {
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (!it->data(Qt::UserRole).toString().isEmpty())
                    editSetChecked(i, it->checkState() != Qt::Checked);
            }
            updateEditRow();
        });
        connect(editDeleteBtn_, &QPushButton::clicked, this, [this] { deleteSelectedFrames(); });
        connect(actShow_, &QAction::triggered, this, [this] { showWindow(); });
        connect(actQuit_, &QAction::triggered, this, [this] { qApp->quit(); });
        new QShortcut(QKeySequence("Ctrl+Return"), this, [this] { resumeOrStart(); });
        new QShortcut(QKeySequence("Ctrl+P"), this, [this] { pause(); });
        connect(searchBtn_, &QPushButton::clicked, this, [this] { runSearch(); });
        connect(searchEdit_, &QLineEdit::returnPressed, this, [this] { runSearch(); });
        connect(clearBtn_, &QPushButton::clicked, this, [this] { clearSearch(); });
        connect(dayCombo_, &QComboBox::currentIndexChanged, this, [this] {
            const QString d = dayCombo_->currentData().toString();
            if (!d.isEmpty() && !searchMode_ && d != viewDay_)
                showDay(d);
        });
        new QShortcut(QKeySequence::Find, this, [this] {
            searchEdit_->setFocus();
            searchEdit_->selectAll();
        });
        // Scoped to the search box on purpose. A window-wide Escape shortcut is
        // handled before the focused widget's key events, so it swallowed Escape
        // inside the inline editors and the text was committed on focus-out.
        auto *escShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), searchEdit_);
        escShortcut->setContext(Qt::WidgetShortcut);
        connect(escShortcut, &QShortcut::activated, this, [this] {
            if (searchMode_)
                clearSearch();
        });

        // ---- filters -------------------------------------------------------------
        // Ctrl+S commits the row being renamed, which is the only editable text left.
        new QShortcut(QKeySequence::Save, this, [this] { commitLabelEdit(); });
        connect(filterAll_, &QPushButton::clicked, this, [this] {
            filterMode_ = 0;
            filterAll_->setChecked(true);
            filterNotes_->setChecked(false);
            applyFilter();
        });
        connect(filterNotes_, &QPushButton::clicked, this, [this] {
            filterMode_ = 1;
            filterNotes_->setChecked(true);
            filterAll_->setChecked(false);
            applyFilter();
        });
        connect(tray_, &QSystemTrayIcon::activated, this,
                [this](QSystemTrayIcon::ActivationReason r) {
                    if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
                        toggleWindow();
                });

        // selection drives the preview; the list handles Up/Down by itself
        connect(framesList_, &QListWidget::currentItemChanged, this,
                [this](QListWidgetItem *now, QListWidgetItem *) {
                    if (!now)
                        return;
                    if (searchMode_) {
                        openSearchItem(now);
                        return;
                    }
                    followTail_ = (framesList_->row(now) == framesList_->count() - 1);
                    showPreview(now);
                });
        // Double-click renames the line after the time, because that label is the
        // part people want to correct. Opening the file is one pane away.
        connect(framesList_, &QListWidget::itemDoubleClicked, this,
                [this](QListWidgetItem *it) { startLabelEdit(it); });
        preview_->onOpen = [this] { openPath(preview_->path()); };

        // ---- status bar segments: the day's rhythm, one click each --------
        statusCapture_ = new QLabel(this);          // an indicator: a stray click must do nothing
        statusDay_ = new QPushButton(this);
        statusWidth_ = new QLabel(this);           // read-only: a stray click must not reconfigure capture
        statusSel_ = new QPushButton(this);
        statusCapture_->setTextFormat(Qt::RichText);
        statusCapture_->setStyleSheet("QLabel { padding: 0 8px; }");
        statusBar()->addPermanentWidget(statusCapture_, 0);
        for (QPushButton *b : {statusDay_, statusSel_}) {
            b->setFlat(true);
            b->setCursor(Qt::PointingHandCursor);
            b->setStyleSheet("QPushButton { border: none; padding: 0 8px; color: palette(text); }"
                             "QPushButton:hover { background: palette(midlight); border-radius: 4px; }");
            statusBar()->addPermanentWidget(b, 0);
        }
        statusWidth_->setStyleSheet("QLabel { padding: 0 8px; color: palette(mid); }");
        statusBar()->addPermanentWidget(statusWidth_, 0);
        statusDay_->setToolTip("Jump back to today");
        statusWidth_->setToolTip("Capture width — change it in Settings (Ctrl+,)");
        statusSel_->setToolTip("Click to clear the selection");
        connect(statusDay_, &QPushButton::clicked, this, [this] {
            viewDay_ = todayString();
            refreshDays();
            refreshFrames(true);
            refresh();
        });
        connect(statusSel_, &QPushButton::clicked, this, [this] { clearSet(); });

        viewDay_ = todayString();
        refresh();
        timer_ = new QTimer(this);
        connect(timer_, &QTimer::timeout, this, [this] { refresh(); });
        timer_->start(3000);
        framesList_->setFocus();
    }

    bool trayAvailable() const { return QSystemTrayIcon::isSystemTrayAvailable(); }

    // One query, from a shell or a keyboard shortcut:
    //   daylapse-gui --search "platform engineering"
    void searchFor(const QString &q)
    {
        if (q.trimmed().isEmpty())
            return;
        searchEdit_->setText(q);
        runSearch();
        showWindow();
    }

    void openTasks() { showTasks(); }
    void openCollage() { showCollage(); }

    void openNote(const QString &text)
    {
        showWindow();      // --note is a synonym for --label on the selected row
        renameCurrent(text);
    }

    void openSlot(const QString &spec) { openSlotFromSpec(spec); }
    void openSlotState(const QString &spec) { setSlotStateAt(spec); }
    void selectSlot(const QString &spec) { selectSlotAt(spec); }
    void framesWidth(const QString &spec) { setFramesWidth(spec.trimmed().toInt()); }
    void ribbonClick(const QString &spec) { probeRibbon(spec, false); }
    void ribbonDblClick(const QString &spec) { probeRibbon(spec, true); }
    void previewDrag(const QString &spec) { probePreviewDrag(spec); }
    void openDay(const QString &day) { showDay(day.trimmed()); }

    // Debug-only entry point for the select-versus-edit split.
    void probeRibbon(const QString &spec, bool dbl)
    {
        if (!qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
            statusBar()->showMessage("--ribbon-probe needs DAYLAPSE_GUI_DEBUG=1", 4000);
            return;
        }
        static const QRegularExpression re(R"(^\s*(\d{1,2}):(\d{2})\s*$)");
        const auto m = re.match(spec.trimmed());
        if (!m.hasMatch())
            return;
        const qint64 t = viewMidnight() + (m.captured(1).toInt() * 60 + m.captured(2).toInt()) * 60;
        ribbon_->probeClick(t, dbl);
    }

    // Debug-only: exercise the preview's pan path.
    void probePreviewDrag(const QString &spec)
    {
        if (!qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
            statusBar()->showMessage("--preview-drag needs DAYLAPSE_GUI_DEBUG=1", 4000);
            return;
        }
        const QStringList parts = spec.split(',');
        if (parts.size() != 2)
            return;
        preview_->probeDrag(parts.at(0).trimmed().toInt(), parts.at(1).trimmed().toInt());
    }

    void setFramesWidth(int w)
    {
        if (!split_)
            return;
        const int total = split_->width() - split_->handleWidth();
        const int fw = qBound(kFramesMin, w, qMin(kFramesMax, total - 320));
        applyingSplit_ = true;
        split_->setSizes({fw, total - fw});
        applyingSplit_ = false;
        syncSearchLeft();
        storeFramesWidth(fw);
        statusBar()->showMessage(QString("frames column %1 px").arg(fw), 4000);
    }

    // The find row mirrors the split: its left box is as wide as the frames column
    // plus the handle, so the search field begins at the preview's left edge.
    void syncSearchLeft()
    {
        if (!searchLeft_ || !split_)
            return;
        // Align the field with the "All" chip in the frames header: ask that widget
        // where it sits instead of deriving the offset from margins and widths,
        // which had been re-calibrated by hand every time the header changed.
        if (!filterAll_)
            return;
        const int target = filterAll_->mapTo(this, QPoint(0, 0)).x();
        const int base = split_->mapTo(this, QPoint(0, 0)).x();
        if (target > base)
            searchLeft_->setFixedWidth(target - base - 6);   // less the row's spacing
    }

    // Splitter sizes only stick once the window has a width, so this runs from a
    // zero-timer after show() rather than from the constructor.
    void applyFramesWidth()
    {
        if (!split_)
            return;
        const int total = split_->width() - split_->handleWidth();
        if (total <= 0)
            return;
        const int fw = qBound(kFramesMin, framesWidthPref(), qMin(kFramesMax, total - 320));
        applyingSplit_ = true;
        split_->setSizes({fw, total - fw});
        applyingSplit_ = false;
        syncSearchLeft();
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "splitter: frames=%d preview=%d (total %d)\n", fw, total - fw, total);
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
            QWidget *h = split_->handle(1);
            const QPoint gp = h->mapTo(this, QPoint(0, 0));
            fprintf(stderr, "splitter handle: x=%d y=%d w=%d h=%d (window %dx%d)\n",
                    gp.x(), gp.y(), h->width(), h->height(), width(), height());
        }
    }

    void openPane(const QString &which)
    {
        if (which.compare("collage", Qt::CaseInsensitive) == 0)
            setPane(Pane::Collages);
        else
            setPane(Pane::Frames);
    }

    void renameCurrent(const QString &text)
    {
        if (auto *it = framesList_->currentItem())
            startLabelEdit(it);
        if (labelEdit_ && labelEdit_->isVisible()) {
            labelEdit_->setText(text);
            commitLabelEdit();
        }
    }

    void renameOpen()
    {
        showWindow();
        if (auto *it = framesList_->currentItem())
            startLabelEdit(it);
    }

    void openZoom(const QString &which)
    {
        if (which == "fit" && !fit_)
            toggleFitDay();
        else if (which != "fit" && fit_)
            toggleFitDay();
    }

    void openFilter(const QString &which)
    {
        filterMode_ = (which == "notes") ? 1 : 0;
        filterAll_->setChecked(filterMode_ == 0);
        filterNotes_->setChecked(filterMode_ == 1);
        applyFilter();
    }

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
    void showEvent(QShowEvent *e) override
    {
        QMainWindow::showEvent(e);
        if (!centred_ && !ribbonDays_.isEmpty()) {
            centreOn(QDateTime::currentSecsSinceEpoch());
            centred_ = true;
        }
    }

    // Leaving the box is a save, and closing the window is a save: the note never
    // depends on the person remembering a keystroke.
    bool eventFilter(QObject *obj, QEvent *ev) override
    {
        // Edit mode separates looking from choosing: a click on a row's text or time shows
        // that frame in the preview and changes nothing about the selection. Only the box
        // beside a row selects it, so a glance at a password cannot become a tick by
        // accident.
        if (editMode_ && obj == framesList_->viewport() && ev->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(ev);
            if (me->button() == Qt::LeftButton) {
                const QModelIndex idx = framesList_->indexAt(me->pos());
                if (idx.isValid()) {
                    const QRect rowRect = framesList_->visualItemRect(framesList_->item(idx.row()));
                    const QRect box(rowRect.left(), rowRect.top(), 22, rowRect.height());
                    if (!box.contains(me->pos())) {
                        moveCurrentOnly(idx.row());     // preview it, select nothing
                        return true;                    // and stop the view from selecting
                    }
                }
            }
        }
        // A set is sticky. Plain arrows move the picture along the day without touching
        // the selection, so a person can check the next frame and still be building the
        // same page. Shift/Ctrl arrows keep their usual meaning (they change the set).
        if (obj == framesList_ && ev->type() == QEvent::KeyPress && (setMode() || editMode_)) {
            auto *k = static_cast<QKeyEvent *>(ev);
            if (k->modifiers() == Qt::NoModifier) {
                int delta = 0;
                switch (k->key()) {
                case Qt::Key_Up: delta = -1; break;
                case Qt::Key_Down: delta = 1; break;
                case Qt::Key_Left: delta = -1; break;
                case Qt::Key_Right: delta = 1; break;
                case Qt::Key_PageUp: delta = -10; break;
                case Qt::Key_PageDown: delta = 10; break;
                case Qt::Key_Escape: clearSet(); return true;
                default: break;
                }
                if (delta != 0) {
                    const int row = qBound(0, framesList_->currentRow() + delta,
                                           framesList_->count() - 1);
                    moveCurrentOnly(row);
                    return true;
                }
            }
        }
        if (obj == labelEdit_) {
            if (ev->type() == QEvent::KeyPress
                && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
                labelEdit_->hide();          // Esc leaves the old label alone
                return true;
            }
            if (ev->type() == QEvent::FocusOut)
                commitLabelEdit();           // clicking elsewhere keeps the edit
        }
        if (obj == slotEdit_) {
            if (ev->type() == QEvent::KeyPress) {
                auto *k = static_cast<QKeyEvent *>(ev);
                if (k->key() == Qt::Key_Escape) {
                    if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                        fprintf(stderr, "slot editor esc: cancelled\n");
                    slotCancelled_ = true;   // set before hiding: hide() fires FocusOut
                    slotEdit_->hide();       // and FocusOut would otherwise commit
                    slotEdit_->clearFocus();
                    return true;
                }
                if (k->key() == Qt::Key_D && (k->modifiers() & Qt::ControlModifier)) {
                    toggleSlotDone();
                    return true;
                }
            }
            if (ev->type() == QEvent::FocusOut)
                commitSlot();              // leaving the box saves, like the note box
        }
        return QMainWindow::eventFilter(obj, ev);
    }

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
            logEvent("resume");
            statusBar()->showMessage("resumed", 3000);
        } else if (state_ != State::Running) {
            run("systemctl --user start " + kService);
            logEvent("resume");
            statusBar()->showMessage("capture started", 3000);
        }
        refresh();
    }

    void pause()
    {
        if (state_ == State::Running) {
            run("systemctl --user kill --signal=STOP " + kService);
            logEvent("pause");
            statusBar()->showMessage("paused", 3000);
        }
        refresh();
    }

    void stop()
    {
        run("systemctl --user stop " + kService);
        logEvent("pause");
        statusBar()->showMessage("capture stopped", 3000);
        refresh();
    }

    static QString indexDb()
    {
        return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
               + "/daylapse/daylapse.db";
    }

    // "when did I…" — one query, and the answer is sittings: a span, a duration
    // and a frame count. daylapse-index does the grouping, so the panel and the
    // command line always agree on what a session is.
    void runSearch()
    {
        const QString q = searchEdit_->text().trimmed();
        if (q.isEmpty()) {
            // Enter on an empty box means "drop the filter", the way it does in
            // every other list. Showing nothing here reads as a broken search.
            clearSearch();
            return;
        }
        if (!QFileInfo::exists(indexDb())) {
            statusBar()->showMessage("no text index yet — run: daylapse index --all", 6000);
            return;
        }
        QString escaped = q;
        escaped.replace("'", "'\\''");
        const QString json =
            run(QString("daylapse-index search '%1' --json --limit 60").arg(escaped), 20000);
        const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
        if (!doc.isObject()) {
            statusBar()->showMessage("search failed — is daylapse-index installed?", 6000);
            return;
        }
        const QJsonObject root = doc.object();
        const QJsonArray sessions = root.value("sessions").toArray();

        if (pane_ != Pane::Frames)
            setPane(Pane::Frames);
        searchMode_ = true;
        searchQuery_ = q;
        followTail_ = false;
        framesList_->setUniformItemSizes(false);   // two-line rows
        framesList_->setWordWrap(true);
        {
            QSignalBlocker block(framesList_);
            framesList_->clear();
            for (const QJsonValue &v : sessions) {
                const QJsonObject s = v.toObject();
                const qint64 start = static_cast<qint64>(s.value("start").toDouble());
                const qint64 end = static_cast<qint64>(s.value("end").toDouble());
                const int frames = s.value("frames").toInt();
                const QString day = s.value("day").toString();
                const QDateTime a = QDateTime::fromSecsSinceEpoch(start);
                const QDateTime b = QDateTime::fromSecsSinceEpoch(end);
                const int mins = qMax(1, int((end - start) / 60));

                auto *item = new QListWidgetItem(
                    QString("%1 %2–%3   ·   %4 min   ·   %5 %6\n%7")
                        .arg(a.toString("MMM dd"), a.toString("HH:mm"), b.toString("HH:mm"))
                        .arg(mins)
                        .arg(frames)
                        .arg(frames == 1 ? "frame" : "frames")
                        // The composed "Title (app)" from the indexer; the raw key
                        // ("com.nousresearch.hermes") is only a fallback for older
                        // indexers that do not send one.
                        .arg(s.value("label").toString().isEmpty()
                                 ? s.value("key").toString()
                                 : s.value("label").toString()));
                item->setData(Qt::UserRole + 1, day);
                item->setData(Qt::UserRole + 2, start);
                const QJsonArray paths = s.value("paths").toArray();
                item->setData(Qt::UserRole + 3,
                              paths.isEmpty() ? QString() : paths.at(0).toString());
                item->setToolTip(s.value("title").toString() + "\n" + s.value("url").toString());
                framesList_->addItem(item);
            }
            // Your own words match too, and they are the only hits that can be
            // about something the screen never showed.
            for (const QJsonValue &v : root.value("notes").toArray()) {
                const QJsonObject n = v.toObject();
                const qint64 epoch = static_cast<qint64>(n.value("epoch").toDouble());
                const QString text = n.value("text").toString();
                auto *item = new QListWidgetItem(
                    QString("✎ your note   %1\n%2")
                        .arg(QDateTime::fromSecsSinceEpoch(epoch).toString("MMM dd HH:mm"),
                             text.simplified().left(80)));
                item->setData(Qt::UserRole + 1, n.value("day").toString());
                item->setData(Qt::UserRole + 2, epoch);
                item->setData(Qt::UserRole + 3, n.value("frame_path").toString());
                item->setToolTip(text);
                framesList_->addItem(item);
            }
        }
        searchHits_ = framesList_->count();
        framesTitle_->setText(QString("Results — \"%1\"").arg(q));
        searchHint_->setText(
            searchHits_ == 0
                ? QString("nothing found")
                : QString("%1 sitting%2 · %3 frames")
                      .arg(searchHits_)
                      .arg(searchHits_ == 1 ? "" : "s")
                      .arg(root.value("total_frames").toInt()));
        clearBtn_->setVisible(true);
        if (searchHits_ > 0) {
            framesList_->setCurrentRow(0);
        } else {
            preview_->clear("Nothing matched");
        }
    }

    void clearSearch()
    {
        if (pane_ != Pane::Frames)
            setPane(Pane::Frames);
        searchMode_ = false;
        searchQuery_.clear();
        clearBtn_->setVisible(false);
        searchHint_->clear();
        searchEdit_->clear();
        followTail_ = true;
        framesList_->setUniformItemSizes(true);
        timelineSig_.clear();
        // Back to today, always. The viewed day followed the last result you
        // clicked, and leaving it there made "Back to day" feel like a bug.
        viewDay_ = todayString();
        {
            QSignalBlocker block(dayCombo_);
            const int idx = dayCombo_->findData(viewDay_);
            if (idx >= 0)
                dayCombo_->setCurrentIndex(idx);
        }
        metaDay_.clear();
        refreshFrames(true);
        refreshTimeline();
        framesList_->setFocus();
    }

    // Selecting a result shows that moment and moves the timeline to its day,
    // but keeps the result list intact so the next sitting is one click away.
    void openSearchItem(QListWidgetItem *item)
    {
        if (!item)
            return;
        const QString day = item->data(Qt::UserRole + 1).toString();
        const qint64 start = item->data(Qt::UserRole + 2).toLongLong();
        const QString path = item->data(Qt::UserRole + 3).toString();
        if (path.isEmpty()) {
            // A hit that only a note matched: show that day and hand the text to
            // the editor, since there is no particular frame to look at.
            if (!day.isEmpty())
                showDay(day);
            return;
        }
        if (!QFileInfo::exists(path))
            return;

        const int row = framesList_->row(item) + 1;
        preview_->setFrame(path,
                           QString("%1   ·   result %2 of %3   ·   %4")
                               .arg(QDateTime::fromSecsSinceEpoch(start).toString("MMM dd, HH:mm"))
                               .arg(row)
                               .arg(framesList_->count())
                               .arg(day));
        viewDay_ = day;
        {
            QSignalBlocker block(dayCombo_);
            const int idx = dayCombo_->findData(day);
            if (idx >= 0)
                dayCombo_->setCurrentIndex(idx);
        }
        refreshTimeline();
        ribbon_->setSelected(start);
    }

    void showDay(const QString &day)
    {
        viewDay_ = day.isEmpty() ? todayString() : day;
        searchMode_ = false;
        timelineSig_.clear();
        if (pane_ == Pane::Collages) {
            selectCollageDay(viewDay_);   // the collages pane has no per-day frames
            refreshTimeline();
            return;
        }
        refreshFrames();
        refreshTimeline();
        refresh();          // the status bar names the day being looked at
    }

    // In the collage pane the day selector picks the row, building the collage
    // first when that day has none.
    void selectCollageDay(const QString &day)
    {
        for (int i = 0; i < framesList_->count(); ++i) {
            auto *it = framesList_->item(i);
            if (it->data(Qt::UserRole + 1).toString() != day)
                continue;
            framesList_->setCurrentRow(i);
            framesList_->scrollToItem(it);
            if (it->data(Qt::UserRole).toString().isEmpty())
                buildCollage(day);
            return;
        }
        statusBar()->showMessage(QString("no frames on %1").arg(day), 4000);
    }

    void refresh()
    {
        const Snapshot s = readState();
        state_ = s.state;
        searchBtn_->setEnabled(QFileInfo::exists(indexDb()));

        QString stateText, colour;
        switch (s.state) {
        case State::Running: stateText = "Capturing"; colour = "#e81123"; break;
        case State::Paused:  stateText = "Paused";    colour = "#f6ac28"; break;
        default:             stateText = "Stopped";   colour = QString();  break;
        }
        actStart_->setEnabled(s.state != State::Running);
        actStart_->setText(s.state == State::Paused ? "Resume capture" : "Start capture");
        actPause_->setEnabled(s.state == State::Running);
        actStop_->setEnabled(s.state != State::Stopped);

        if (statusCapture_) {
            // The interval is a setting, not a control: showing "60 s" here made the
            // state word look like it could be changed, and a stray click misreads as one.
            const QString dot = s.state == State::Running ? "#e81123"
                                : s.state == State::Paused ? "#f6ac28"
                                                           : "palette(mid)";
            statusCapture_->setText(
                QString("<span style='color:%1'>●</span>&nbsp;%2")
                    .arg(dot, s.state == State::Running ? "capturing"
                            : s.state == State::Paused ? "paused" : "stopped"));
            statusCapture_->setToolTip(
                QString("%1 · one frame every %2 s\nClick to %3")
                    .arg(s.state == State::Running ? "capturing"
                         : s.state == State::Paused ? "paused" : "stopped")
                    .arg(configInt("interval", 60))
                    .arg(s.state == State::Running ? "pause" : "start or resume"));
            const QString day = viewDay_.isEmpty() ? todayString() : viewDay_;
            // the pane's own count, so the segment describes what is on screen
            const int shown = framesList_ ? framesList_->count() : s.framesToday;
            statusDay_->setText(QString("%1 · %2 frames").arg(day).arg(shown));
            const int w = configInt("width", 1600);
            statusWidth_->setText(w > 0 ? QString("%1 px").arg(w) : QString("screen"));
            const int chosen = selectedPaths().size();
            statusSel_->setVisible(chosen > 0);
            statusSel_->setText(QString("%1 selected").arg(chosen));
        }
        tray_->setIcon(stateIcon(s.state));
        setWindowIcon(stateIcon(s.state));
        setWindowTitle(QString("daylapse — %1").arg(stateText));
        const QString word = s.state == State::Running ? "capturing"
                             : s.state == State::Paused ? "paused" : "stopped";
        tray_->setToolTip(QString("daylapse — %1 · %2 s · %3 frames today")
                              .arg(word).arg(configInt("interval", 60)).arg(s.framesToday));
        actShow_->setText(isVisible() ? "Hide window" : "Show window");

        if (pane_ == Pane::Collages) {
            QStringList days = daysWithFrames() + collageDays();
            days.removeDuplicates();
            const QDateTime db = QFileInfo(dataDir() + "/daylapse.db").lastModified();
            if (days.size() != collageCount_ || db != collageDbMtime_) {
                collageDbMtime_ = db;
                refreshCollages();
            }
        } else {
            refreshFrames();
        }
        refreshDays();
        refreshTimeline();
    }

    // One process call per day, not per frame: titles, notes and the task count
    // all arrive together from `daylapse-index meta`.
    void fetchMeta(const QString &day, bool force = false)
    {
        if (!force && day == metaDay_ && !frameMeta_.isEmpty())
            return;
        frameMeta_.clear();
        const QString json = run(QString("daylapse-index meta --day %1").arg(day), 8000);
        const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
        if (!doc.isObject())
            return;
        const QJsonObject root = doc.object();
        openTasks_ = root.value("todo_count").toInt();
        for (const QJsonValue &v : root.value("frames").toArray()) {
            const QJsonObject f = v.toObject();
            frameMeta_.insert(
                f.value("path").toString(),
                {f.value("label").toString(), f.value("url").toString(),
                 f.value("note").toString(), QString::number(f.value("changed").toInt()),
                 f.value("custom").toBool() ? "1" : "0",
                 f.value("short").toString()});
        }
        metaDay_ = day;
    }

    void applyFilter()
    {
        if (pane_ == Pane::Frames)
            refreshFrames(true);
    }

    // Frames and collages share the list pane. Switching keeps one selection model
    // rather than two widgets that have to agree about scroll position.
    void setPane(Pane p)
    {
        if (p == Pane::Collages && pane_ != Pane::Collages) {
            // The viewed day first, then any other day that has frames but no
            // collage, up to a handful so the click never hangs for a minute.
            const QString day = viewDay_.isEmpty() ? todayString() : viewDay_;
            if (!QFileInfo::exists(collagesDir() + "/" + day + ".png"))
                buildCollage(day);
            buildMissingCollages(6);
        }
        pane_ = p;
        if (searchMode_) {
            searchMode_ = false;
            clearBtn_->setVisible(false);
            searchHint_->clear();
            searchEdit_->clear();
        }
        menuFramesAct_->setChecked(p == Pane::Frames);
        menuCollagesAct_->setChecked(p == Pane::Collages);
        filterAll_->setVisible(p == Pane::Frames);
        filterNotes_->setVisible(p == Pane::Frames);
        // The day selector stays put in both panes: hiding it slid every button in
        // the row sideways, which reads as the whole toolbar jumping.
        dayCombo_->setVisible(true);
        framesList_->setUniformItemSizes(true);
        framesList_->setWordWrap(false);
        refreshList();
    }

    QStringList daysWithFrames() const
    {
        QStringList out;
        for (const QString &d : QDir(framesDir()).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            if (QDir(framesDir() + "/" + d).entryList({"*.jpg"}, QDir::Files).size() > 0)
                out.append(d);
        return out;
    }

    QStringList collageDays() const
    {
        QStringList out;
        for (const QString &f : QDir(collagesDir()).entryList({"*.png"}, QDir::Files))
            out.append(QFileInfo(f).completeBaseName());
        return out;
    }

    // The Collage button means "show me my days"; a day that has frames but no
    // collage gets one built rather than silently missing from the list.
    void buildMissingCollages(int limit)
    {
        const QStringList have = collageDays();
        QStringList todo;
        for (const QString &d : daysWithFrames())
            if (!have.contains(d) && !collageBuilding_.contains(d))
                todo.append(d);
        if (todo.isEmpty())
            return;
        todo.sort();
        std::reverse(todo.begin(), todo.end());       // newest first
        if (todo.size() > limit)
            todo = todo.mid(0, limit);
        for (int i = 0; i < todo.size(); ++i) {
            const QString &day = todo.at(i);
            collageBuilding_.insert(day);
            statusBar()->showMessage(
                QString("building the collage for %1… (%2 of %3)").arg(day).arg(i + 1).arg(todo.size()));
            QCoreApplication::processEvents();
            run(QString("daylapse collage %1").arg(day), 60000);
            collageBuilding_.remove(day);
        }
        statusBar()->showMessage(QString("%1 collage(s) built").arg(todo.size()), 3000);
        collageCount_ = -1;
    }

    void buildCollage(const QString &day)
    {
        if (day.isEmpty() || collageBuilding_.contains(day))
            return;
        collageBuilding_.insert(day);
        statusBar()->showMessage(QString("building the collage for %1…").arg(day));
        QCoreApplication::processEvents();
        run(QString("daylapse collage %1").arg(day), 60000);
        collageBuilding_.remove(day);
        collageCount_ = -1;
        refreshCollages();
    }

    void refreshList()
    {
        if (pane_ == Pane::Collages)
            refreshCollages();
        else
            refreshFrames(true);
    }

    void refreshCollages()
    {
        QDir dir(collagesDir());
        // Rows are days, not files: a day with frames and no collage still belongs
        // in the list, marked as not built yet.
        QStringList days = daysWithFrames() + collageDays();
        days.removeDuplicates();
        days.sort();
        std::reverse(days.begin(), days.end());

        collageSummary_.clear();
        const QString json = run("daylapse-index notes --json", 6000);
        for (const QJsonValue &v : QJsonDocument::fromJson(json.toUtf8()).array()) {
            const QJsonObject o = v.toObject();
            if (o.value("kind").toString() == "day")
                collageSummary_.insert(o.value("day").toString(), o.value("text").toString());
        }

        collageCount_ = days.size();
        framesTitle_->setText(QString("Daily collage (%1)").arg(days.size()));
        const QString keep = currentFramePath();
        QSignalBlocker block(framesList_);
        framesList_->clear();
        for (const QString &day : days) {
            const QString path = collagesDir() + "/" + day + ".png";
            const bool built = QFileInfo::exists(path);
            const QString summary = collageSummary_.value(day).simplified();
            QString shown;
            if (!built)
                shown = collageBuilding_.contains(day) ? QString("  building…")
                                                       : QString("  no collage yet");
            else if (!summary.isEmpty())
                shown = "  " + QFontMetrics(framesList_->font())
                                   .elidedText(summary, Qt::ElideRight, 230);
            auto *item = new QListWidgetItem(QString("%1%2").arg(day, shown));
            item->setData(Qt::UserRole, built ? path : QString());
            item->setData(Qt::UserRole + 1, day);
            item->setToolTip(!built ? "no collage yet — select the row to build it"
                                    : summary.isEmpty() ? "double-click to write the day summary"
                                                        : summary);
            framesList_->addItem(item);
            if (built && path == keep)
                framesList_->setCurrentItem(item);
        }
        if (!days.isEmpty() && framesList_->currentRow() < 0)
            framesList_->setCurrentRow(0);
        showPreview(framesList_->currentItem());
    }

    void refreshFrames(bool force = false)
    {
        if (searchMode_)
            return;                 // results own the list until "Back to day"
        framesList_->setWordWrap(false);   // one line per frame; the pencil must not wrap
        const QString day = viewDay_.isEmpty() ? todayString() : viewDay_;

        // The list is cleared and rebuilt every few seconds while capture runs, and a
        // rebuild drops the selection. That is what made a five-slide set collapse to one
        // the moment a screenshot arrived: the set lives in the list's selection.
        QStringList keepSelected;
        QString sameDayAs;
        for (int i = 0; i < framesList_->count(); ++i) {
            auto *it = framesList_->item(i);
            if (it->isSelected())
                keepSelected << it->data(Qt::UserRole).toString();
            if (i == 0)
                sameDayAs = QFileInfo(it->data(Qt::UserRole).toString()).dir().dirName();
        }
        QDir dir(framesDir() + "/" + day);
        const auto files = dir.entryInfoList({"*.jpg"}, QDir::Files, QDir::Name);
        fetchMeta(day);
        if (frameMeta_.size() < files.size())
            fetchMeta(day, true);      // a frame arrived since the last meta call

        int shown = 0;
        for (const auto &fi : files)
            if (filterMode_ == 0 || frameMeta_.value(fi.absoluteFilePath()).value(4) == "1")
                ++shown;
        // The title has to stay short when filtered: the pane is a fixed width and
        // a suffix on the long form was simply clipped.
        titleStem_ = filterMode_ == 1 ? QString("Edited")
                                     : (day == todayString() ? QString("Frames today")
                                                             : QString("Frames"));
        framesTitleBase_ =
            filterMode_ == 1
                ? QString("Edited — %1 (%2 of %3)").arg(day).arg(shown).arg(files.size())
                : (day == todayString() ? QString("Frames today — %1 (%2)").arg(day).arg(files.size())
                                        : QString("Frames — %1 (%2)").arg(day).arg(files.size()));
        applyFramesTitle();

        const QString keep = currentFramePath();
        const int prevRow = framesList_->currentRow();
        // Ticks survive a rebuild: a new screenshot arriving must not clear what the
        // person has already chosen.
        QStringList ticked;
        if (editMode_)
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (it->checkState() == Qt::Checked)
                    ticked << it->data(Qt::UserRole).toString();
            }
        if (!force && framesList_->count() == shown && shown > 0) {
            // same number of entries: only refresh the newest row's title
            return;
        }
        const bool wasTail = followTail_;

        QSignalBlocker block(framesList_);
        framesList_->clear();
        // A label that repeats says nothing new: show it once and leave the rows
        // under it bare, so a run of the same window reads as one block and a
        // change of window is the only thing that draws the eye.
        QString lastShownLabel;
        for (const auto &fi : files) {
            const QString path = fi.absoluteFilePath();
            const QStringList meta = frameMeta_.value(path);
            const QString note = meta.value(2);            // kept for the pencil only
            const bool edited = meta.value(4) == "1";
            if (filterMode_ == 1 && !edited)
                continue;

            const QString n = fi.completeBaseName();      // 20261207-214600
            const QString time = n.section('-', 1, 1);
            const QString pretty = time.size() == 6
                                       ? time.left(2) + ":" + time.mid(2, 2)
                                       : n;
            // The title is what the frame was about; its size never was.
            // meta value 0 is the label; value 5 (added below) is the short form
            // whose elision still leaves the application visible.
            QString what = meta.value(5).isEmpty() ? meta.value(0) : meta.value(5);
            if (what.isEmpty())
                what = meta.value(1);                     // url, then app
            if (what.isEmpty())
                what = "—";                               // captured, not indexed yet
            what.replace('\n', ' ');
            if (what.size() > 42)
                what = what.left(39) + "…";

            const bool repeat = (what == lastShownLabel);
            lastShownLabel = what;

            // The pencil leads the row so it survives elision: an annotated
            // frame must be visible without widening the pane.
            auto *item = new QListWidgetItem(
                repeat ? QString("%1 %2").arg(note.isEmpty() ? " " : "✎", pretty)
                       : QString("%1 %2  %3").arg(note.isEmpty() ? " " : "✎", pretty, what));
            item->setData(Qt::UserRole, path);
            item->setToolTip(QString("%1\n%2\n%3  ·  %4 KB")
                                 .arg(path, meta.value(0), meta.value(1))
                                 .arg(fi.size() / 1024));
            framesList_->addItem(item);
        }

        int row = -1;
        if (pendingCurrentRow_ >= 0) {
            row = qBound(0, pendingCurrentRow_, framesList_->count() - 1);
            pendingCurrentRow_ = -1;
        } else if (!keep.isEmpty()) {
            row = rowOfPath(keep);
        }
        // Nothing in particular was asked for: stay where the eye was rather than
        // jumping to the newest frame. A deleted or vanished row leaves the cursor at its
        // own index, which now holds the entry that followed it.
        if (row < 0 && prevRow >= 0)
            row = qBound(0, prevRow, framesList_->count() - 1);
        if (row < 0)
            row = framesList_->count() - 1;
        followTail_ = (row == framesList_->count() - 1) && wasTail;
        if (row >= 0) {
            setCurrentWithoutSelecting(row);
            framesList_->scrollToItem(framesList_->item(row));
        }
        if (editMode_ && !ticked.isEmpty()) {
            syncEditChecks();
            syncingEdit_ = true;
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (ticked.contains(it->data(Qt::UserRole).toString())) {
                    it->setCheckState(Qt::Checked);
                    it->setSelected(true);
                }
            }
            syncingEdit_ = false;
            updateEditRow();
        } else if (editMode_) {
            syncEditChecks();
        }
        if (sameDayAs == day && !keepSelected.isEmpty()) {
            QSignalBlocker blocker(framesList_);
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (keepSelected.contains(it->data(Qt::UserRole).toString()))
                    it->setSelected(true);
            }
            updateSelectionUi();
        }
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "refresh: row %d of %d (%s)%s\n", row, framesList_->count(),
                    row >= 0 ? qPrintable(framesList_->item(row)->text().trimmed()) : "none",
                    editMode_ ? " [edit]" : "");
        showPreview(framesList_->currentItem());
    }

    int rowOfPath(const QString &path) const
    {
        for (int i = 0; i < framesList_->count(); ++i)
            if (framesList_->item(i)->data(Qt::UserRole).toString() == path)
                return i;
        return -1;
    }

    QString currentFramePath() const
    {
        auto *it = framesList_->currentItem();
        return it ? it->data(Qt::UserRole).toString() : QString();
    }




    // ---- edit mode: select frames, then delete them --------------------------
    // Edit is a mode, not a keystroke, because deleting is the one action here that
    // cannot be undone by pressing something else. The two selections are kept apart:
    // outside Edit a multi-selection builds a note set, inside Edit it means "these".
    void setEditMode(bool on)
    {
        editMode_ = on;
        editRow_->setVisible(on);
        syncEditChecks();          // add or remove the box beside every row
        framesList_->clearSelection();
        if (!on) {
            updateSelectionUi();
            return;
        }
        film_->setVisible(false);
        noteRow_->setVisible(false);
        applyFramesTitle();
        updateEditRow();
    }

    // A box beside every row, because ticking a box is the gesture people reach for when
    // the question is "which of these". It is the source of truth while Edit is on; the
    // selection follows it, and a row click moves the box.
    void syncEditChecks()
    {
        if (!framesList_)
            return;
        syncingEdit_ = true;
        for (int i = 0; i < framesList_->count(); ++i) {
            auto *it = framesList_->item(i);
            if (it->data(Qt::UserRole).toString().isEmpty())
                continue;                       // note rows carry no frame
            if (editMode_) {
                it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
                if (!it->data(Qt::CheckStateRole).isValid())
                    it->setCheckState(Qt::Unchecked);
            } else {
                it->setFlags(it->flags() & ~Qt::ItemIsUserCheckable);
                it->setData(Qt::CheckStateRole, QVariant());   // no box when not editing
            }
        }
        syncingEdit_ = false;
    }

    void editSetChecked(int row, bool on)
    {
        auto *it = framesList_->item(row);
        if (!it)
            return;
        syncingEdit_ = true;
        it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        it->setSelected(on);
        syncingEdit_ = false;
    }


    // A programmatic move of the cursor must not rebuild the selection: the strip's set
    // is an extended selection, and setCurrentRow() replaces it with one row — which is
    // how a five-slide card collapsed to one the moment a screenshot arrived.
    void setCurrentWithoutSelecting(int row)
    {
        if (!framesList_ || row < 0 || row >= framesList_->count())
            return;
        framesList_->setCurrentItem(framesList_->item(row), QItemSelectionModel::NoUpdate);
    }

    // The status bar's selection segment is derived from the list, so anything that
    // changes the selection has to refresh it rather than wait for the next poll.
    void updateSelectionSegment()
    {
        if (!statusSel_)
            return;
        const int chosen = selectedPaths().size();
        statusSel_->setVisible(chosen > 0);
        statusSel_->setText(QString("%1 selected").arg(chosen));
    }

    void updateEditRow()
    {
        if (!editRow_)
            return;
        const int n = selectedPaths().size();
        editCount_->setText(n == 0 ? "nothing selected"
                                   : QString("%1 selected").arg(n));
        editDeleteBtn_->setEnabled(n > 0);
        applyFramesTitle();
    }

    // Debug-only entry: the same work the dialog confirms, without the dialog, because a
    // modal box cannot be driven reliably by synthetic input in this session.
    void deleteSelectedFramesNow(bool permanent)
    {
        const QStringList picked = selectedPaths();
        if (picked.isEmpty())
            return;
        // Where the eye should land afterwards: the entry that sat before the first one
        // removed. Jumping to the newest frame loses the place entirely.
        int anchor = -1;
        for (int i = 0; i < framesList_->count(); ++i)
            if (framesList_->item(i)->isSelected()) {
                anchor = i;
                break;
            }
        pendingCurrentRow_ = anchor > 0 ? anchor - 1 : 0;
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "delete: %d picked, first at row %d, cursor -> %d\n",
                    int(picked.size()), anchor, pendingCurrentRow_);
        const QString trashRoot = mediaRoot() + "/.trash";
        int moved = 0, failed = 0;
        for (const QString &path : picked) {
            const QFileInfo info(path);
            bool ok = false;
            if (permanent) {
                ok = QFile::remove(path);
            } else {
                const QString dayDir = trashRoot + "/" + info.dir().dirName();
                QDir().mkpath(dayDir);
                QString target = dayDir + "/" + info.fileName();
                for (int n = 1; QFileInfo::exists(target); ++n)
                    target = QString("%1/%2-%3.%4").arg(dayDir, info.completeBaseName())
                                 .arg(n).arg(info.suffix());
                ok = QFile::rename(path, target);
            }
            ok ? ++moved : ++failed;
        }
        QProcess proc;
        proc.start("daylapse-index", {"forget", "--frames", picked.join(",")});
        proc.waitForFinished(20000);
        logEvent(QString("delete %1 %2 frames").arg(permanent ? "purged" : "trashed").arg(moved));
        metaDay_.clear();
        refreshFrames(true);
        updateEditRow();
        statusBar()->showMessage(
            QString("%1 %2 (%3 failed)").arg(moved)
                .arg(permanent ? "deleted for good" : "moved to " + trashRoot).arg(failed), 9000);
    }

    void deleteSelectedFrames()
    {
        const QStringList picked = selectedPaths();
        if (picked.isEmpty())
            return;

        QMessageBox box(this);
        box.setWindowTitle("Delete frames");
        box.setText(QString("Delete %1 frame(s)?").arg(picked.size()));
        // One sentence per line of thought, no hard wraps: Qt wraps to the dialog's
        // width, and manual breaks looked like a broken line inside a sentence.
        box.setInformativeText("Move to trash keeps them recoverable in the archive folder. "
                               "Delete permanently is for things that must not stay — a "
                               "password, a card number — and cannot be undone.");
        QPushButton *trash = box.addButton("Move to trash", QMessageBox::AcceptRole);
        QPushButton *purge = box.addButton("Delete permanently", QMessageBox::DestructiveRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        const bool permanent = box.clickedButton() == purge;
        if (box.clickedButton() != trash && !permanent)
            return;

        const QString trashRoot = mediaRoot() + "/.trash";
        int moved = 0, failed = 0;
        for (const QString &path : picked) {
            const QFileInfo info(path);
            bool ok = false;
            if (permanent) {
                ok = QFile::remove(path);
            } else {
                const QString dayDir = trashRoot + "/" + info.dir().dirName();
                QDir().mkpath(dayDir);
                QString target = dayDir + "/" + info.fileName();
                for (int n = 1; QFileInfo::exists(target); ++n)
                    target = QString("%1/%2-%3.%4").arg(dayDir, info.completeBaseName())
                                 .arg(n).arg(info.suffix());
                ok = QFile::rename(path, target);
            }
            ok ? ++moved : ++failed;
        }

        // The index must not keep describing pictures that are gone.
        QStringList args{"forget", "--frames", picked.join(",")};
        QProcess proc;
        proc.start("daylapse-index", args);
        proc.waitForFinished(20000);

        logEvent(QString("delete %1 %2 frames").arg(permanent ? "purged" : "trashed").arg(moved));
        metaDay_.clear();
        refreshFrames(true);
        updateEditRow();
        if (failed)
            statusBar()->showMessage(
                QString("%1 %2 (%3 could not be %4)").arg(moved)
                    .arg(permanent ? "deleted for good" : "moved to " + trashRoot)
                    .arg(failed).arg(permanent ? "deleted" : "moved"), 9000);
        else
            statusBar()->showMessage(
                permanent ? QString("%1 frame(s) deleted for good").arg(moved)
                          : QString("%1 frame(s) moved to %2").arg(moved).arg(trashRoot), 8000);
    }

    // ---- crop: save over, or save beside ------------------------------------
    void updateCropInfo()
    {
        if (!cropInfo_)
            return;
        const QRect r = preview_->selectionInImage();
        if (r.isNull() || r.width() < 8 || r.height() < 8) {
            cropInfo_->setText("Drag a rectangle over the frame");
            saveCropBtn_->setEnabled(false);
            saveCopyBtn_->setEnabled(false);
        } else {
            cropInfo_->setText(QString("selection %1 × %2").arg(r.width()).arg(r.height()));
            saveCropBtn_->setEnabled(true);
            saveCopyBtn_->setEnabled(true);
        }
    }

    // A copy has to land directly after its source in a name-sorted folder. Frame names
    // are fixed-width stamps, so a suffix would sort wrong against the next frame; the
    // next free second does the job and stays a legal frame name.
    QString nextFreeStampPath(const QString &source) const
    {
        QFileInfo info(source);
        QDateTime when = QDateTime::fromString(info.completeBaseName(), "yyyyMMdd-HHmmss");
        if (!when.isValid())
            when = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch());
        for (int step = 1; step < 60; ++step) {
            const QDateTime candidate = when.addSecs(step);
            const QString path = info.dir().filePath(
                candidate.toString("yyyyMMdd-HHmmss") + "." + info.suffix());
            if (!QFileInfo::exists(path))
                return path;
        }
        return info.dir().filePath(info.completeBaseName() + "-copy." + info.suffix());
    }

    void saveCrop(bool asCopy)
    {
        const QRect r = preview_->selectionInImage();
        if (r.isNull() || r.width() < 8 || r.height() < 8) {
            statusBar()->showMessage("crop: drag a rectangle first", 4000);
            return;
        }
        const QString source = preview_->path();
        QImage img(source);
        if (img.isNull()) {
            statusBar()->showMessage("crop: the frame cannot be read", 5000);
            return;
        }
        const QImage cropped = img.copy(r);
        const QString target = asCopy ? nextFreeStampPath(source) : source;

        // Written through QSaveFile so an interrupted write cannot leave a half frame in
        // the archive, which would then be indexed as one.
        QSaveFile out(target);
        if (!out.open(QIODevice::WriteOnly) || !cropped.save(&out, "JPG", 92) || !out.commit()) {
            statusBar()->showMessage("crop: could not write " + target, 6000);
            return;
        }
        logEvent(QString("crop %1 %2").arg(asCopy ? "copy" : "over").arg(target));

        cropBtn_->setChecked(false);
        if (asCopy) {
            const QString shown = target;
            refreshFrames(true);
            for (int i = 0; i < framesList_->count(); ++i) {
                if (framesList_->item(i)->data(Qt::UserRole).toString() == shown) {
                    framesList_->setCurrentRow(i);
                    break;
                }
            }
            statusBar()->showMessage("crop saved as " + QFileInfo(target).fileName(), 8000);
        } else {
            preview_->reload();
            statusBar()->showMessage("cropped in place: " + QFileInfo(target).fileName()
                                         + " — re-index the day to refresh its text", 9000);
        }
    }

    // ---- selected set → markdown page --------------------------------------
    bool setMode() const { return !editMode_ && film_ && film_->paths().size() >= 2; }

    // Selecting a different current row is how the preview changes; doing it with
    // NoUpdate leaves the set exactly as it was.
    void moveCurrentOnly(int row)
    {
        if (!framesList_ || row < 0 || row >= framesList_->count())
            return;
        auto *it = framesList_->item(row);
        framesList_->setCurrentItem(it, QItemSelectionModel::NoUpdate);
        framesList_->scrollToItem(it, QAbstractItemView::EnsureVisible);
    }

    // The one deliberate way out of a set, besides clicking a single frame in the pane.
    void clearSet()
    {
        if (!framesList_)
            return;
        const QString keep = currentFramePath();
        framesList_->clearSelection();
        for (int i = 0; i < framesList_->count() && !keep.isEmpty(); ++i) {
            if (framesList_->item(i)->data(Qt::UserRole).toString() == keep) {
                moveCurrentOnly(i);
                break;
            }
        }
        film_->setPaths({});
        updateSelectionUi();
        statusBar()->showMessage("set closed", 4000);
    }

    QStringList selectedPaths() const
    {
        QStringList out;
        if (!framesList_)
            return out;
        for (int i = 0; i < framesList_->count(); ++i) {
            auto *it = framesList_->item(i);
            if (it->isSelected() && !it->data(Qt::UserRole).toString().isEmpty())
                out << it->data(Qt::UserRole).toString();
        }
        return out;
    }

    void updateSelectionUi()
    {
        if (!film_ || !noteRow_)
            return;
        if (editMode_) {
            syncingEdit_ = true;
            for (int i = 0; i < framesList_->count(); ++i) {
                auto *it = framesList_->item(i);
                if (!it->data(Qt::UserRole).toString().isEmpty())
                    it->setCheckState(it->isSelected() ? Qt::Checked : Qt::Unchecked);
            }
            syncingEdit_ = false;
            updateEditRow();
            return;
        }
        const QStringList picked = selectedPaths();
        // A set larger than its display order would be misleading, so the strip keeps
        // any order the person has set and only rebuilds when the membership changes.
        QStringList ordered;
        for (const QString &p : film_->paths())
            if (picked.contains(p))
                ordered << p;
        for (const QString &p : picked)
            if (!ordered.contains(p))
                ordered << p;
        film_->setPaths(ordered);

        updateSelectionSegment();
        const bool plural = ordered.size() >= 2;
        film_->setVisible(plural);
        noteRow_->setVisible(plural);
        if (plural)
            syncSlideRow();
        else if (slideRow_)
            slideRow_->setVisible(false);
        createNoteBtn_->setEnabled(plural && !noteTitle_->text().trimmed().isEmpty());

        if (plural) {
            applyFramesTitle();
            if (noteTitle_->text().trimmed().isEmpty()) {
                const QString day = dayCombo_ ? dayCombo_->currentData().toString() : QString();
                noteTitle_->setPlaceholderText(QString("Title for these %1 frames").arg(ordered.size()));
                Q_UNUSED(day);
            }
        } else {
            film_->setPaths({});
            applyFramesTitle();
        }
    }

    // One place decides what the pane header says, so a meta refresh cannot wipe the
    // selection count and a selection cannot invent a title the pane never had.
    void applyFramesTitle()
    {
        if (!framesTitle_)
            return;
        if (editMode_) {
            const int n = selectedPaths().size();
            framesTitle_->setText(n ? QString("Edit — %1 selected").arg(n)
                                    : QString("Edit — tick frames, then Delete"));
            return;
        }
        const int n = film_ ? film_->paths().size() : 0;
        if (n >= 2)
            framesTitle_->setText(QString("%1 — %2 selected").arg(titleStem_).arg(n));
        else
            framesTitle_->setText(framesTitleBase_.isEmpty() ? QString("Frames today")
                                                             : framesTitleBase_);
    }


    // ---- slides, sentences and their marks ---------------------------------
    // A sidecar lives beside the notes, not beside the frames: frames rotate out, the
    // note keeps what was said about them.
    QString sidecarDir() const { return notesDir() + "/annotations"; }

    QString sidecarPathFor(const QString &frame) const
    {
        return sidecarDir() + "/" + QFileInfo(frame).completeBaseName() + ".json";
    }

    void saveSentence(const QString &frame, const QString &text)
    {
        const QString path = sidecarPathFor(frame);
        QJsonObject root;
        QFile in(path);
        if (in.open(QIODevice::ReadOnly))
            root = QJsonDocument::fromJson(in.readAll()).object();
        in.close();
        if (text.trimmed().isEmpty())
            root.remove("sentence");
        else
            root.insert("sentence", text);
        // Nothing left to say about this frame: the file should not linger.
        if (root.isEmpty() || (root.size() == 1 && root.contains("frame"))) {
            QFile::remove(path);
            return;
        }
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly))
            return;
        if (!root.contains("frame"))
            root.insert("frame", QFileInfo(frame).fileName());
        out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        out.commit();
    }

    QString loadSentence(const QString &frame) const
    {
        QFile in(sidecarPathFor(frame));
        if (!in.open(QIODevice::ReadOnly))
            return {};
        return QJsonDocument::fromJson(in.readAll()).object().value("sentence").toString();
    }

    void syncSlideRow()
    {
        const QStringList paths = film_->paths();
        if (paths.isEmpty() || !slideRow_) {
            if (slideRow_)
                slideRow_->setVisible(false);
            return;
        }
        const int i = qBound(0, film_->current(), int(paths.size()) - 1);
        const QString path = paths.at(i);
        if (!sentences_.contains(path))
            sentences_.insert(path, loadSentence(path));
        updatingSlide_ = true;
        slideLabel_->setText(QString("Slide %1 of %2").arg(i + 1).arg(paths.size()));
        slideSentence_->setText(sentences_.value(path));
        slideSentence_->setPlaceholderText(
            QString("One sentence for slide %1 — it lands under the picture in the note").arg(i + 1));
        updatingSlide_ = false;
        slideRow_->setVisible(true);
    }

    void annotateCurrent()
    {
        const QString path = film_->paths().value(film_->current());
        if (path.isEmpty())
            pathIsEmptyWarn();
        if (path.isEmpty())
            return;
        if (annotateWin_) {
            annotateWin_->raise();
            annotateWin_->activateWindow();
            return;
        }
        auto *w = new AnnotateWindow(path, this);
        w->sidecarPath = [this](const QString &f) { return sidecarPathFor(f); };
        w->setAttribute(Qt::WA_DeleteOnClose);
        annotateWin_ = w;
        w->loadExisting();
        w->show();
        w->raise();
        w->activateWindow();
    }

    void pathIsEmptyWarn()
    {
        statusBar()->showMessage("pick a slide in the strip first", 4000);
    }

    void editParagraph()
    {
        QDialog dlg(this);
        dlg.setWindowTitle("Paragraph for the note");
        dlg.resize(620, 300);
        auto *lay = new QVBoxLayout(&dlg);
        auto *hint = new QLabel("This opens the page, above the first slide.", &dlg);
        hint->setStyleSheet("color: palette(mid);");
        auto *edit = new QPlainTextEdit(noteParagraph_, &dlg);
        edit->setPlaceholderText("What this session was about, in a few lines");
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        lay->addWidget(hint);
        lay->addWidget(edit, 1);
        lay->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (dlg.exec() == QDialog::Accepted) {
            noteParagraph_ = edit->toPlainText().trimmed();
            if (paragraphBtn_)
                paragraphBtn_->setText(noteParagraph_.isEmpty() ? "Paragraph…"
                                                               : "Paragraph \u2022");
        }
    }

    QString writeManifest(const QStringList &picked) const
    {
        QJsonObject man;
        man.insert("title", noteTitle_->text().trimmed());
        man.insert("day", dayCombo_ ? dayCombo_->currentData().toString() : QString());
        man.insert("out", notesDir());
        man.insert("annotations", sidecarDir());
        man.insert("link_style", configValue("note_link_style", "wiki"));
        man.insert("copy_mode", configValue("note_copy_mode", "downscaled"));
        man.insert("max_width", configInt("note_max_width", 1280));
        man.insert("quality", configInt("note_quality", 75));
        man.insert("annotated_format", configValue("note_annotated_format", "jpg"));
        man.insert("annotated_quality", configInt("note_annotated_quality", 88));
        if (!noteParagraph_.isEmpty())
            man.insert("paragraph", noteParagraph_);
        QJsonArray slides;
        for (const QString &path : picked) {
            QJsonObject s;
            s.insert("frame", path);
            const QString sentence = sentences_.value(path, loadSentence(path));
            if (!sentence.trimmed().isEmpty())
                s.insert("sentence", sentence);
            slides.append(s);
        }
        man.insert("slides", slides);
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(dir);
        const QString path = dir + "/note-manifest.json";
        QSaveFile fh(path);
        if (!fh.open(QIODevice::WriteOnly))
            return {};
        fh.write(QJsonDocument(man).toJson(QJsonDocument::Indented));
        if (!fh.commit())
            return {};
        return path;
    }

    void createNote()
    {
        const QStringList picked = film_->paths();
        const QString title = noteTitle_->text().trimmed();
        if (picked.size() < 2 || title.isEmpty())
            return;
        // The page is handed over in one file: order, sentences, paragraph and the
        // settings that shape the copies. The panel keeps no other knowledge of the
        // note format.
        const QString manifest = writeManifest(picked);
        if (manifest.isEmpty()) {
            statusBar()->showMessage("create note: the manifest could not be written", 6000);
            return;
        }
        QStringList args{"bundle", "--manifest", manifest};
        QProcess proc;
        proc.start("daylapse-index", args);
        if (!proc.waitForFinished(30000)) {
            statusBar()->showMessage("create note: the indexer did not answer", 6000);
            return;
        }
        const QString out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
        if (proc.exitCode() == 0 && !out.isEmpty()) {
            statusBar()->showMessage("note written: " + out, 12000);
            logEvent("note " + QFileInfo(out).fileName());
            noteTitle_->clear();
            noteParagraph_ = QString();
            if (paragraphBtn_)
                paragraphBtn_->setText("Paragraph…");
            sentences_.clear();
            clearSet();                     // the page exists; the set is finished
        } else {
            statusBar()->showMessage(QString("create note failed: %1")
                                         .arg(QString::fromUtf8(proc.readAllStandardError())
                                                  .trimmed()),
                                     8000);
        }
    }


    // ---- settings ----------------------------------------------------------
    // Everything configurable lives in one dialog; the two controls people touch during
    // the day (interval, capture width) stay on row 1 as shortcuts to the same keys.
    void openSettings()
    {
        QDialog dlg(this);
        dlg.setWindowTitle("Settings");
        dlg.resize(560, 460);
        auto *outer = new QVBoxLayout(&dlg);

        auto *capBox = new QGroupBox("Capture", &dlg);
        auto *capForm = new QFormLayout(capBox);
        auto *interval = new QSpinBox(capBox);
        interval->setRange(5, 3600);
        interval->setSuffix(" s");
        interval->setValue(configInt("interval", 60));
        interval->setToolTip("Seconds between screenshots");
        auto *width = new QComboBox(capBox);
        addComboItem(width, "1280px", 1280);
        addComboItem(width, "1600px", 1600);
        addComboItem(width, "1920px", 1920);
        addComboItem(width, "Screen", 0);
        {
            const int stored = configInt("width", 1600);
            const int idx = width->findData(stored);
            width->setCurrentIndex(idx >= 0 ? idx : 1);
        }
        auto *dirRow = new QWidget(capBox);
        auto *dirLay = new QHBoxLayout(dirRow);
        dirLay->setContentsMargins(0, 0, 0, 0);
        auto *dirEdit = new QLineEdit(framesDir(), dirRow);
        auto *dirPick = new QPushButton("Browse…", dirRow);
        dirLay->addWidget(dirEdit, 1);
        dirLay->addWidget(dirPick, 0);
        capForm->addRow("Every", interval);
        capForm->addRow("Frame width", width);
        capForm->addRow("Archive folder", dirRow);

        auto *noteBox = new QGroupBox("Notes", &dlg);
        auto *noteForm = new QFormLayout(noteBox);
        auto *notesRow = new QWidget(noteBox);
        auto *notesLay = new QHBoxLayout(notesRow);
        notesLay->setContentsMargins(0, 0, 0, 0);
        auto *notesEdit = new QLineEdit(notesDir(), notesRow);
        auto *notesPick = new QPushButton("Browse…", notesRow);
        notesLay->addWidget(notesEdit, 1);
        notesLay->addWidget(notesPick, 0);
        auto *noteWidth = new QSpinBox(noteBox);
        noteWidth->setRange(640, 2560);
        noteWidth->setSuffix(" px");
        noteWidth->setValue(configInt("note_max_width", 1280));
        auto *noteQuality = new QSpinBox(noteBox);
        noteQuality->setRange(50, 95);
        noteQuality->setValue(configInt("note_quality", 75));
        noteForm->addRow("Notes folder", notesRow);
        noteForm->addRow("Image width", noteWidth);
        noteForm->addRow("Image quality", noteQuality);

        auto *cardBox = new QGroupBox("Collages", &dlg);
        auto *cardForm = new QFormLayout(cardBox);
        auto *cardWidth = new QSpinBox(cardBox);
        cardWidth->setRange(1200, 3200);
        cardWidth->setSingleStep(200);
        cardWidth->setSuffix(" px");
        cardWidth->setValue(configInt("collage_width", 2400));
        auto *cardQuality = new QSpinBox(cardBox);
        cardQuality->setRange(50, 95);
        cardQuality->setValue(configInt("collage_quality", 88));
        cardForm->addRow("Card width", cardWidth);
        cardForm->addRow("Card quality", cardQuality);

        auto *hint = new QLabel(
            "The interval and frame width also sit on row 1; both write the same settings.", &dlg);
        hint->setStyleSheet("color: palette(mid);");
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel,
                                             &dlg);
        outer->addWidget(capBox);
        outer->addWidget(noteBox);
        outer->addWidget(cardBox);
        outer->addWidget(hint);
        outer->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        connect(dirPick, &QPushButton::clicked, &dlg, [&] {
            const QString d = QFileDialog::getExistingDirectory(&dlg, "Archive folder",
                                                                framesDir());
            if (!d.isEmpty())
                dirEdit->setText(d);
        });
        connect(notesPick, &QPushButton::clicked, &dlg, [&] {
            const QString d = QFileDialog::getExistingDirectory(&dlg, "Notes folder",
                                                                notesDir());
            if (!d.isEmpty())
                notesEdit->setText(d);
        });

        if (dlg.exec() != QDialog::Accepted)
            return;

        const QString newDir = dirEdit->text().trimmed();
        const QString newNotes = notesEdit->text().trimmed();
        const bool dirChanged = !newDir.isEmpty() && newDir != framesDir();
        setConfigValue("note_max_width", QString::number(noteWidth->value()));
        setConfigValue("note_quality", QString::number(noteQuality->value()));
        setConfigValue("collage_width", QString::number(cardWidth->value()));
        setConfigValue("collage_quality", QString::number(cardQuality->value()));
        if (!newNotes.isEmpty()) {
            QDir().mkpath(newNotes);
            setConfigValue("notes_dir", newNotes);
        }
        if (dirChanged) {
            QDir().mkpath(newDir);
            setConfigValue("dir", newDir);
            viewDay_ = todayString();
            refreshDays();
            refreshFrames(true);
        }
        // The two hot controls carry their own restart logic; setting them here keeps the
        // row and the dialog from disagreeing.
        // These two change what the capture unit does, so they are written and the unit
        // restarted here: there is no control on the window to delegate to any more.
        const int wantInterval = interval->value();
        const int wantWidth = width->currentData().toInt();
        bool restart = false;
        if (wantInterval != configInt("interval", 60)) {
            setConfigValue("interval", QString::number(wantInterval));
            restart = true;
        }
        if (wantWidth != configInt("width", 1600)) {
            setConfigValue("width", QString::number(wantWidth));
            restart = true;
        }
        if (restart && (state_ == State::Running || state_ == State::Paused)) {
            run("systemctl --user restart " + kService);
            run("sleep 0.4");
        }
        refresh();
        statusBar()->showMessage("settings saved", 4000);
    }

    void showShortcuts()
    {
        QMessageBox box(this);
        box.setWindowTitle("Keyboard shortcuts");
        box.setTextFormat(Qt::RichText);
        box.setText(QString(
            "<table cellpadding=4>"
            "<tr><td><b>Space</b></td><td>play / pause the day</td></tr>"
            "<tr><td><b>← →</b></td><td>previous / next frame</td></tr>"
            "<tr><td><b>Shift+← →</b></td><td>move a slide within the set</td></tr>"
            "<tr><td><b>Ctrl+click, Shift+click</b></td><td>build a set</td></tr>"
            "<tr><td><b>Ctrl+A</b></td><td>select every frame shown</td></tr>"
            "<tr><td><b>Ctrl+N</b></td><td>create a note from the set</td></tr>"
            "<tr><td><b>Ctrl+Shift+N</b></td><td>create a collage from the set</td></tr>"
            "<tr><td><b>Esc</b></td><td>close the set, the card, or an editor</td></tr>"
            "<tr><td><b>A / T</b></td><td>annotate: arrow / text</td></tr>"
            "<tr><td><b>Delete</b></td><td>annotate: remove the selected mark</td></tr>"
            "</table>"));
        box.exec();
    }

    void suggestFrames()
    {
        const QString day = dayCombo_ ? dayCombo_->currentData().toString() : QString();
        if (day.isEmpty())
            return;
        QProcess proc;
        proc.start("daylapse-index", {"collage", "--day", day, "--cells", "6", "--json"});
        if (!proc.waitForFinished(20000) || proc.exitCode() != 0) {
            statusBar()->showMessage("suggest: the indexer did not answer", 5000);
            return;
        }
        const QJsonArray picks = QJsonDocument::fromJson(proc.readAllStandardOutput())
                                     .object().value("picks").toArray();
        QStringList paths;
        for (const QJsonValue &v : picks)
            paths << v.toObject().value("path").toString();
        // A day of near-identical screens gives the collage selection nothing to
        // separate; fall back to even spacing so the button always proposes a set.
        if (paths.size() < 2) {
            const int rows = framesList_->count();
            const int want = qMin(6, rows);
            for (int i = 0; i < want; ++i) {
                const int row = rows <= 1 ? 0 : qRound(i * (rows - 1) / double(want - 1));
                auto *it = framesList_->item(row);
                if (it)
                    paths << it->data(Qt::UserRole).toString();
            }
        }
        framesList_->clearSelection();
        for (int i = 0; i < framesList_->count(); ++i) {
            auto *it = framesList_->item(i);
            if (paths.contains(it->data(Qt::UserRole).toString()))
                it->setSelected(true);
        }
        updateSelectionUi();
        statusBar()->showMessage(QString("suggest: %1 frames proposed — edit the set as you like")
                                     .arg(paths.size()), 8000);
    }

    // ---- playback -------------------------------------------------------------
    // The frames list is the clock: stepping it moves the preview, the list
    // selection and the ribbon playhead together, because they are all reactions
    // to that one selection.
    bool stepFrame(int delta)
    {
        if (pane_ != Pane::Frames || searchMode_ || framesList_->count() == 0)
            return false;
        int row = framesList_->currentRow();
        if (row < 0)
            row = delta > 0 ? -1 : framesList_->count();
        const int next = row + delta;
        if (next < 0 || next >= framesList_->count())
            return false;
        followTail_ = false;
        setCurrentWithoutSelecting(next);
        // Centre the row being played: at the bottom edge it reads as a list that
        // happens to move, not as a film.
        framesList_->scrollToItem(framesList_->item(next), QAbstractItemView::PositionAtCenter);
        if (playing_) {
            // Keep the playhead on screen while the day runs past the window.
            seekPlayheadIntoView(epochOfItem(framesList_->item(next)));
        }
        return true;
    }

    // A frame row's epoch comes from its own file name, so nothing has to be kept
    // in step with the model: 20261211-164100.jpg.
    qint64 epochOfItem(QListWidgetItem *it) const
    {
        if (!it)
            return 0;
        const QString name = QFileInfo(it->data(Qt::UserRole).toString()).completeBaseName();
        const QDateTime dt = QDateTime::fromString(name, "yyyyMMdd-HHmmss");
        return dt.isValid() ? dt.toSecsSinceEpoch() : 0;
    }

    void seekPlayheadIntoView(qint64 epoch)
    {
        if (!ribbonScroll_ || epoch <= 0)
            return;
        const int x = ribbon_->xFor(epoch);
        const int left = ribbonScroll_->horizontalScrollBar()->value();
        const int width = ribbonScroll_->viewport()->width();
        if (x < left + 8 || x > left + width - 8)
            centreOn(epoch);
    }

    // The transport is one machine with a direction, not two players. The button for
    // the way it is running shows a pause; the other still shows its arrow and, pressed
    // while running, turns the day around where it stands.
    void startPlayback(int dir)
    {
        if (pane_ != Pane::Frames || searchMode_ || framesList_->count() < 2)
            return;
        const int last = framesList_->count() - 1;
        int row = framesList_->currentRow();
        if (dir > 0)
            row = (row < 0 || row >= last) ? 0 : row;        // at the end: run it again
        else
            row = (row < 0 || row <= 0) ? last : row;        // at the start: rewind from the end
        framesList_->setCurrentRow(row);
        playDir_ = dir;
        playing_ = true;
        updatePlayIcons();
        playTimer_->start(int(1000 / playFps_));
        statusBar()->showMessage(
            QString("playing %1 at %2 fps").arg(dir > 0 ? "forward" : "backwards").arg(playFps_),
            2500);
        syncPlayhead();
    }

    void stopPlayback()
    {
        playing_ = false;
        if (playTimer_)
            playTimer_->stop();
        updatePlayIcons();
        syncPlayhead();
    }

    void togglePlayback(int dir)
    {
        if (playing_ && playDir_ == dir)
            stopPlayback();
        else
            startPlayback(dir);
    }

    void updatePlayIcons()
    {
        const bool fwd = playing_ && playDir_ > 0;
        const bool rev = playing_ && playDir_ < 0;
        playBtn_->setIcon(QIcon::fromTheme(fwd ? "media-playback-pause" : "media-playback-start"));
        playBtn_->setToolTip(fwd ? "Pause" : "Play the day like a movie");
        revBtn_->setIcon(rev ? QIcon::fromTheme("media-playback-pause")
                             : flippedIcon("media-playback-start"));
        revBtn_->setToolTip(rev ? "Pause" : "Play the day backwards");
    }

    // A theme has no "play backwards" glyph; the forward one mirrored is the same
    // shape turned around, which is exactly the meaning.
    QIcon flippedIcon(const QString &name)
    {
        const QIcon src = QIcon::fromTheme(name);
        const QPixmap pm = src.pixmap(16, 16);
        if (pm.isNull())
            return src;
        return QIcon(QPixmap::fromImage(pm.toImage().mirrored(true, false)));
    }

    void setPlayFps(double fps)
    {
        playFps_ = fps;
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "playback: %g fps\n", fps);
        if (speedCombo_ && qAbs(speedCombo_->currentData().toDouble() - fps) > 0.001) {
            const int i = speedCombo_->findData(fps);
            if (i >= 0)
                speedCombo_->setCurrentIndex(i);
        }
        if (playTimer_) {
            playTimer_->setInterval(int(1000 / fps));
            if (playing_)
                playTimer_->start(int(1000 / fps));
        }
    }

    void syncPlayhead()
    {
        if (!ribbon_)
            return;
        qint64 epoch = 0;
        if (pane_ == Pane::Frames && !searchMode_)
            epoch = epochOfItem(framesList_->currentItem());
        ribbon_->setPlayhead(playing_ ? epoch : 0, playing_, playDir_);
    }

    void showPreview(QListWidgetItem *item)
    {
        if (!item) {
            preview_->clear();
            return;
        }
        const QString path = item->data(Qt::UserRole).toString();
        if (path.isEmpty())
            return;   // a search row for a day note has no frame of its own
        syncPlayhead();
        if (pane_ == Pane::Collages) {
            const QString day = item->data(Qt::UserRole + 1).toString();
            if (item->data(Qt::UserRole).toString().isEmpty()) {
                // No PNG yet: build it, then show it.
                preview_->clear(QString("%1 — building the collage…").arg(day));
                buildCollage(day);
                return;
            }
            const QString summary = collageSummary_.value(day).simplified();
            preview_->setFrame(path, QString("%1   ·   %2")
                                         .arg(day,
                                              summary.isEmpty()
                                                  ? "no summary yet — double-click the row to write one"
                                                  : summary));
            return;
        }
        const QString stamp = QDateTime::fromSecsSinceEpoch(frameEpoch(path)).toString("HH:mm");
        const int idx = framesList_->row(item) + 1;
        const QString what = frameMeta_.value(path).value(0);
        preview_->setFrame(path, QString("%1   ·   %2 of %3%4")
                                      .arg(stamp)
                                      .arg(idx)
                                      .arg(framesList_->count())
                                      .arg(what.isEmpty() ? QString() : "   ·   " + what));
        ribbon_->setSelected(frameEpoch(path));
    }

    // The editor follows the selection, but never throws away unsaved typing:
    // arrow-keying through a day should not cost you a sentence.
    // Renaming a frame row in place: the field covers the text after the time.
    void startLabelEdit(QListWidgetItem *item)
    {
        if (!item || searchMode_)
            return;
        const QString path = item->data(Qt::UserRole).toString();
        if (path.isEmpty())
            return;
        labelIsCollage_ = (pane_ == Pane::Collages);
        labelDay_ = labelIsCollage_ ? item->data(Qt::UserRole + 1).toString() : QString();
        if (!labelEdit_) {
            labelEdit_ = new QLineEdit(framesList_->viewport());
            labelEdit_->installEventFilter(this);
            connect(labelEdit_, &QLineEdit::returnPressed, this, [this] { commitLabelEdit(); });
            // A scrolling list cannot keep a child widget over a row.
            connect(framesList_->verticalScrollBar(), &QScrollBar::valueChanged, labelEdit_,
                    &QWidget::hide);
            labelEdit_->hide();
        }
        labelPath_ = path;
        if (labelIsCollage_) {
            labelEdit_->setText(collageSummary_.value(labelDay_));
            labelEdit_->setPlaceholderText("what was this day?  empty clears the summary");
        } else {
            labelEdit_->setText(frameMeta_.value(path).value(0));
            labelEdit_->setPlaceholderText("what was this?  empty restores the automatic title");
        }

        const QRect r = framesList_->visualItemRect(item);
        const int timeW = QFontMetrics(framesList_->font())
                              .horizontalAdvance(labelIsCollage_ ? "0000-00-00  " : "00:00  ") + 6;
        labelEdit_->setGeometry(r.left() + timeW, r.top() + 1,
                                qMax(80, r.width() - timeW - 6), r.height() - 2);
        labelEdit_->show();
        labelEdit_->raise();
        labelEdit_->setFocus();
        labelEdit_->selectAll();
        statusBar()->showMessage("rename this frame — Enter saves, Esc cancels", 5000);
    }

    void commitLabelEdit()
    {
        if (!labelEdit_ || !labelEdit_->isVisible())
            return;
        const QString text = labelEdit_->text().trimmed();
        const QString path = labelPath_;
        const bool asSummary = labelIsCollage_;
        const QString day = labelDay_;
        labelEdit_->hide();
        QString arg = text;
        arg.replace("\"", "\\\"");
        QString cmd;
        if (asSummary && text.isEmpty()) {
            // Clearing used to delete the day note, which is a silent data loss in
            // a field people empty by reflex. Clearing is an explicit menu action.
            statusBar()->showMessage("empty keeps the summary — right-click the row to clear it", 4000);
            return;
        }
        if (asSummary) {
            // The day's summary is the day note: one place, already exported.
            cmd = QString("daylapse note --day %1 --text \"%2\"").arg(day, arg);
        } else {
            if (path.isEmpty())
                return;
            QString quoted = path;
            quoted.replace("'", "'\\''");
            cmd = QString("daylapse-index label --frame '%1' --text \"%2\"").arg(quoted, arg);
        }
        const QString out = run(cmd, 6000);
        statusBar()->showMessage(out.section('\n', 0, 0), 4000);
        metaDay_.clear();                 // the label lives in the meta payload
        refreshList();
    }

    // The planner editor: one line, anchored over the block it will fill.
    void openSlotEditor(const QString &day, qint64 start, qint64 end, int id, const QString &text)
    {
        if (!slotEdit_) {
            slotEdit_ = new QLineEdit(ribbon_);
            slotEdit_->setPlaceholderText("what happened in this block?");
            slotEdit_->installEventFilter(this);
            connect(slotEdit_, &QLineEdit::returnPressed, this, [this] { commitSlot(); });
            slotEdit_->hide();
        }
        slotDay_ = day;
        slotStart_ = start;
        slotEnd_ = end;
        slotId_ = id;

        const QString range = QString("%1–%2")
                                  .arg(QDateTime::fromSecsSinceEpoch(start).toString("HH:mm"),
                                       QDateTime::fromSecsSinceEpoch(end).toString("HH:mm"));
        slotEdit_->setText(text);
        slotEdit_->setPlaceholderText(range + "   what happened?   Enter saves, Esc cancels");
        const int x = ribbon_->xForEpoch(start);
        const int w = qBound(220, ribbon_->xForEpoch(end) - x, 460);
        slotEdit_->setGeometry(x + 1, ribbon_->planTop() + 1, w, kPlanH - 2);
        if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
            fprintf(stderr, "slot editor %s..%s for %s (%d min)\n",
                    qPrintable(range.left(5)), qPrintable(range.right(5)),
                    qPrintable(day), int((end - start) / 60));
        slotEdit_->show();
        slotEdit_->raise();
        slotEdit_->setFocus();
        slotEdit_->selectAll();
        statusBar()->showMessage(id < 0 ? QString("new planner entry %1").arg(range)
                                        : QString("editing #%1  %2").arg(id).arg(range), 5000);
    }

    void editSlot(int id)
    {
        for (const RibbonDay &d : ribbonDays_) {
            for (const SlotItem &s : d.plans) {
                if (s.id == id) {
                    openSlotEditor(d.day, s.start, s.end, s.id, s.text);
                    return;
                }
            }
        }
    }

    // `--slot-state "13:05 done"`: find the entry covering that time and set it,
    // which is the action the right-click menu performs.
    void setSlotStateAt(const QString &spec)
    {
        static const QRegularExpression re(R"(^\s*(\d{1,2}):(\d{2})\s+(planned|done|missed)\s*$)",
                                          QRegularExpression::CaseInsensitiveOption);
        const auto m = re.match(spec.trimmed());
        if (!m.hasMatch()) {
            statusBar()->showMessage("expected: 13:05 done | missed | planned", 5000);
            return;
        }
        const qint64 midnight = viewMidnight();
        const qint64 t = midnight + (m.captured(1).toInt() * 60 + m.captured(2).toInt()) * 60;
        for (const RibbonDay &d : ribbonDays_)
            for (const SlotItem &sl : d.plans)
                if (t >= sl.start && t < sl.end) {
                    setSlotState(sl.id, m.captured(3).toLower());
                    return;
                }
        statusBar()->showMessage(QString("no planner entry at %1").arg(m.captured(0)), 4000);
    }

    // `--slot-select "13:05"`: put the keyboard on the block covering that time,
    // so the arrows can be exercised without guessing pixel coordinates.
    void selectSlotAt(const QString &spec)
    {
        static const QRegularExpression re(R"(^\s*(\d{1,2}):(\d{2})\s*$)");
        const auto m = re.match(spec.trimmed());
        if (!m.hasMatch()) {
            statusBar()->showMessage("expected: --slot-select 13:05", 4000);
            return;
        }
        const qint64 t = viewMidnight() + (m.captured(1).toInt() * 60 + m.captured(2).toInt()) * 60;
        for (const RibbonDay &d : ribbonDays_)
            for (const SlotItem &sl : d.plans)
                if (t >= sl.start && t < sl.end) {
                    if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG"))
                        fprintf(stderr, "select: id=%d at %s\n", sl.id, qPrintable(spec));
                    ribbon_->selectSlot(sl.id);
                    statusBar()->showMessage(
                        QString("selected %1–%2 · ←/→ moves 15 min")
                            .arg(QDateTime::fromSecsSinceEpoch(sl.start).toString("HH:mm"),
                                 QDateTime::fromSecsSinceEpoch(sl.end).toString("HH:mm")),
                        6000);
                    return;
                }
        statusBar()->showMessage(QString("no planner entry at %1").arg(spec), 4000);
    }

    void shiftSlot(int id, int minutes)
    {
        const QString out = run(QString("daylapse slot move %1 %2").arg(id).arg(minutes), 5000);
        const QString line = out.section('\n', 0, 0).trimmed();
        statusBar()->showMessage(line.isEmpty() ? "entry not moved" : line + "   ·   ←/→ moves 15 min", 3000);
        timelineSig_.clear();
        refreshTimeline();
        ribbon_->setFocus();
    }

    void setSlotState(int id, const QString &state)
    {
        const QString out = run(QString("daylapse slot state %1 %2").arg(id).arg(state), 5000);
        statusBar()->showMessage(out.section('\n', 0, 0), 3000);
        timelineSig_.clear();
        refreshTimeline();
    }

    void deleteSlot(int id)
    {
        const QString out = run(QString("daylapse slot rm %1").arg(id), 5000);
        statusBar()->showMessage(out.isEmpty() ? "entry deleted" : out.section('\n', 0, 0), 3000);
        timelineSig_.clear();
        refreshTimeline();
    }

    // Ctrl+D while editing: the plan either happened or it did not.
    void toggleSlotDone()
    {
        if (slotId_ < 0)
            return;
        QString state = "planned";
        for (const RibbonDay &d : ribbonDays_)
            for (const SlotItem &s : d.plans)
                if (s.id == slotId_)
                    state = s.state;
        const QString out = run(QString("daylapse slot state %1 %2")
                                    .arg(slotId_).arg(state == "done" ? "planned" : "done"), 5000);
        statusBar()->showMessage(out.section('\n', 0, 0), 3000);
        slotEdit_->hide();
        slotId_ = -1;
        timelineSig_.clear();
        refreshTimeline();
    }

    void commitSlot()
    {
        if (!slotEdit_ || !slotEdit_->isVisible())
            return;
        if (slotCancelled_) {          // Esc pressed: drop what was typed
            slotCancelled_ = false;
            slotEdit_->hide();
            return;
        }
        QString text = slotEdit_->text().trimmed();
        qint64 start = slotStart_;
        qint64 end = slotEnd_;

        // Typing the range into the box is how people actually write these
        // ("06:00 - 06:30 testing slot"), so take the range from the text when
        // it is there and keep the rest as the label.
        int m1 = 0, m2 = 0;
        QString label;
        if (parseSlotRange(text, &m1, &m2, &label)) {
            const QDate d = QDate::fromString(slotDay_, "yyyy-MM-dd");
            const qint64 midnight = QDateTime(d.isValid() ? d : QDate::currentDate(), QTime(0, 0))
                                        .toSecsSinceEpoch();
            start = midnight + m1 * 60;
            end = midnight + m2 * 60;
            text = label;
        }

        const QString hm1 = QDateTime::fromSecsSinceEpoch(start).toString("HH:mm");
        const QString hm2 = QDateTime::fromSecsSinceEpoch(end).toString("HH:mm");
        QString cmd;
        if (slotId_ >= 0 && text.isEmpty()) {
            // Clearing the words used to delete the block, which is a trap. Keep
            // the old text; deleting is an explicit menu action.
            statusBar()->showMessage("empty text keeps the old label — right-click to delete", 4000);
            slotId_ = -1;
            return;
        }
        if (slotId_ >= 0) {
            cmd = QString("daylapse slot edit %1 \"%2-%3 %4\"")
                      .arg(slotId_).arg(hm1, hm2, text);
        } else if (!text.isEmpty()) {
            cmd = QString("daylapse slot add \"%1-%2 %3\" --day %4")
                      .arg(hm1, hm2, text, slotDay_);
        }
        slotEdit_->hide();
        slotId_ = -1;
        ribbon_->setFocus(Qt::OtherFocusReason);
        if (!cmd.isEmpty()) {
            const QString out = run(cmd, 6000);
            statusBar()->showMessage(out.isEmpty() ? "planner entry not saved"
                                                   : out.section('\n', 0, 0), 5000);
        }
        timelineSig_.clear();        // force the ribbon to reload its slots
        refreshTimeline();
    }

    // `--slot "13:00-14:00 text"`: the editor is what a person uses, and this is
    // what a script or a hotkey uses to reach the same place.
    void openSlotFromSpec(const QString &spec)
    {
        static const QRegularExpression re(
            R"(^\s*(\d{1,2}):?(\d{2})?\s*(?:-|–|to)\s*(\d{1,2}):?(\d{2})?\s*(.*)$)");
        const auto m = re.match(spec);
        if (!m.hasMatch()) {
            statusBar()->showMessage("expected: 13:00-14:00 what happened", 6000);
            return;
        }
        const int s1 = m.captured(1).toInt() * 60 + m.captured(2).toInt();
        const int s2 = m.captured(3).toInt() * 60 + m.captured(4).toInt();
        const qint64 midnight = viewMidnight();
        showWindow();
        openSlotEditor(viewDay_.isEmpty() ? todayString() : viewDay_,
                       midnight + s1 * 60, midnight + qMax(s2, s1 + 30) * 60, -1,
                       m.captured(5).trimmed());
    }

    void showCollage()
    {
        const QString day = viewDay_.isEmpty() ? todayString() : viewDay_;
        statusBar()->showMessage(QString("building the collage for %1…").arg(day));
        QCoreApplication::processEvents();
        const QString out = run(QString("daylapse collage %1").arg(day), 60000);
        const QString path = out.section('\n', 0, 0).trimmed();
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            statusBar()->showMessage("collage failed — is ImageMagick installed?", 8000);
            return;
        }
        statusBar()->showMessage(QString("collage: %1").arg(path), 6000);
        openPath(path);
    }

    void showTasks()
    {
        const QString json = run("daylapse-index todos --json", 6000);
        const QJsonArray arr = QJsonDocument::fromJson(json.toUtf8()).array();

        QDialog dlg(this);
        dlg.setWindowTitle(QString("Tasks — %1 open").arg(arr.size()));
        dlg.resize(600, 420);
        auto *lay = new QVBoxLayout(&dlg);
        auto *hint = new QLabel("Every \"- [ ] text\" line in a note lands here. Tick one to close it.", &dlg);
        hint->setWordWrap(true);
        lay->addWidget(hint);
        auto *list = new QListWidget(&dlg);
        list->setAlternatingRowColors(true);
        for (const QJsonValue &v : arr) {
            const QJsonObject t = v.toObject();
            auto *it = new QListWidgetItem(t.value("text").toString(), list);
            it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
            it->setCheckState(t.value("done").toBool() ? Qt::Checked : Qt::Unchecked);
            it->setData(Qt::UserRole, t.value("id").toInt());
        }
        lay->addWidget(list, 1);
        QObject::connect(list, &QListWidget::itemChanged, list, [this](QListWidgetItem *it) {
            const int id = it->data(Qt::UserRole).toInt();
            const QString verb = it->checkState() == Qt::Checked ? "done" : "open";
            run(QString("daylapse-index todo %1 %2").arg(verb).arg(id), 4000);
            fetchMeta(viewDay_, true);
        });
        auto *box = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
        QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        lay->addWidget(box);
        dlg.exec();
        fetchMeta(viewDay_, true);
    }

    static qint64 frameEpoch(const QString &path)
    {
        const QString base = QFileInfo(path).completeBaseName();   // 20261208-213005
        const QDate d = QDate::fromString(base.section('-', 0, 0), "yyyyMMdd");
        const QTime t = QTime::fromString(base.section('-', 1, 1), "HHmmss");
        if (d.isValid() && t.isValid())
            return QDateTime(d, t).toSecsSinceEpoch();
        return 0;
    }

    void seekTo(qint64 when)
    {
        // Clicking the capture lane on another day has to move the panel there
        // first: the frame list only ever holds one day, so a nearest-match inside
        // it would land on the wrong day and look like the click did nothing.
        const QString day = QDateTime::fromSecsSinceEpoch(when).toString("yyyy-MM-dd");
        const bool hasFrames = QDir(framesDir() + "/" + day).entryList({"*.jpg"}, QDir::Files).size() > 0;
        if (day != viewDay_) {
            if (!hasFrames) {
                statusBar()->showMessage(QString("no frames on %1").arg(day), 4000);
                return;
            }
            if (searchMode_) {
                searchMode_ = false;
                clearBtn_->setVisible(false);
                searchHint_->clear();
                searchEdit_->clear();
                framesList_->setUniformItemSizes(true);
            }
            viewDay_ = day;
            {
                QSignalBlocker block(dayCombo_);
                int idx = dayCombo_->findData(day);
                if (idx < 0) {
                    addComboItem(dayCombo_, day, day);
                    idx = dayCombo_->count() - 1;
                }
                dayCombo_->setCurrentIndex(idx);
            }
            metaDay_.clear();
            timelineSig_.clear();
            refreshFrames(true);
            refreshTimeline();
            centreOn(when);              // the fortnight window moved with the day
        }

        // nearest frame to the clicked moment
        int best = -1;
        qint64 bestDelta = LLONG_MAX;
        for (int i = 0; i < framesList_->count(); ++i) {
            const qint64 t = frameEpoch(framesList_->item(i)->data(Qt::UserRole).toString());
            const qint64 delta = qAbs(t - when);
            if (delta < bestDelta) { bestDelta = delta; best = i; }
        }
        if (best >= 0) {
            framesList_->setCurrentRow(best);
            framesList_->scrollToItem(framesList_->item(best));
            statusBar()->showMessage(
                QString("%1 · nearest frame %2 min away")
                    .arg(day)
                    .arg(qMax<qint64>(0, bestDelta / 60)),
                3000);
        }
    }

    void refreshTimeline()
    {
        const QString day = viewDay_.isEmpty() ? todayString() : viewDay_;
        const QDate date = QDate::fromString(day, "yyyy-MM-dd");
        const DayData d = loadDay(framesDir() + "/" + day);

        // The ribbon covers a fortnight, so a plan written last week and one for
        // next week sit on the same axis: seven days back, seven forward.
        const QDate centre = date.isValid() ? date : QDate::currentDate();
        const QDate firstDay = centre.addDays(-7);
        QVector<RibbonDay> days;
        QString slotsSig;
        QJsonArray slotRows;
        {
            const QString json = run(
                QString("daylapse-index slot ls --json --since %1").arg(firstDay.toString("yyyy-MM-dd")),
                6000);
            slotRows = QJsonDocument::fromJson(json.toUtf8()).array();
            // State and times belong in the signature: a right-click from another
            // process (CLI, hotkey) must repaint, and so must a moved block.
            for (const QJsonValue &v : slotRows) {
                const QJsonObject o = v.toObject();
                slotsSig += QString("%1,%2,%3,%4,%5;")
                                .arg(o.value("id").toInt())
                                .arg(o.value("text").toString())
                                .arg(o.value("state").toString())
                                .arg(qint64(o.value("start").toDouble()))
                                .arg(qint64(o.value("end").toDouble()));
            }
        }
        for (int i = 0; i < 15; ++i) {
            const QDate dd = firstDay.addDays(i);
            RibbonDay rd;
            rd.day = dd.toString("yyyy-MM-dd");
            rd.start = QDateTime(dd, QTime(0, 0)).toSecsSinceEpoch();
            const DayData dayData = (rd.day == d.day) ? d : loadDay(framesDir() + "/" + rd.day);
            rd.stamps = dayData.stamps;
            rd.paused = dayData.paused;
            for (const QJsonValue &v : slotRows) {
                const QJsonObject o = v.toObject();
                if (o.value("day").toString() != rd.day)
                    continue;
                SlotItem s;
                s.id = o.value("id").toInt();
                s.start = static_cast<qint64>(o.value("start").toDouble());
                s.end = static_cast<qint64>(o.value("end").toDouble());
                s.text = o.value("text").toString();
                s.state = o.value("state").toString();
                if (s.state.isEmpty())
                    s.state = o.value("done").toInt() != 0 ? "done" : "planned";
                rd.plans.append(s);
            }
            days.append(rd);
        }

        const QString sig = QString("%1:%2:%3:%4:%5")
                                .arg(d.stamps.size())
                                .arg(d.stamps.isEmpty() ? 0 : d.stamps.last())
                                .arg(d.paused.size())
                                .arg(day, slotsSig);
        if (sig != timelineSig_) {
            timelineSig_ = sig;
            ribbonDays_ = days;
            applyRibbonZoom();
            const QString label = day == todayString() ? QString("Today — %1").arg(day)
                                                       : QString("%1").arg(day);
            timelineTitle_->setText(
                d.stamps.isEmpty()
                    ? label + " — no frames"
                    : QString("%1, first frame %2")
                          .arg(label,
                               QDateTime::fromSecsSinceEpoch(d.stamps.first()).time().toString("HH:mm")));
        }
        if (!searchMode_) {
            if (auto *it = framesList_->currentItem())
                ribbon_->setSelected(frameEpoch(it->data(Qt::UserRole).toString()));
        }
    }

    // pxPerHour 60 shows a day in about 1.4 screens; Fit squeezes a whole day into
    // the visible width, which is the week-at-a-glance mode.
    void applyRibbonZoom()
    {
        ribbon_->setData(ribbonDays_, pxPerHour_, viewDay_);
        dayHeader_->setData(ribbonDays_, pxPerHour_, todayString());
        dayHeader_->setOffset(ribbonScroll_->horizontalScrollBar()->value());
    }

    void zoomBy(int dir)
    {
        static const int steps[] = {24, 40, 60, 90, 120, 180};
        int idx = 2;
        for (int i = 0; i < 6; ++i)
            if (steps[i] == pxPerHour_)
                idx = i;
        idx = qBound(0, idx + dir, 5);
        pxPerHour_ = steps[idx];
        fit_ = false;
        applyRibbonZoom();
        statusBar()->showMessage(QString("%1 px per hour").arg(pxPerHour_), 2000);
    }

    // Fit the viewed day's 24 hours to the viewport and put 00:00 on the left edge.
    // The scroll value is set from a timer because the content width, and with it the
    // scrollbar's range, only updates after the widget has been laid out again.
    void fitDayToWindow()
    {
        fit_ = true;
        // A quarter hour of the previous day before 00:00 and the same after 24:00,
        // so the first and last cells are not sliced by the pane edge. The fit is
        // 24 h 30 min across the viewport, and the scroll sits 15 min before midnight.
        constexpr double kPadHours = 0.5;      // 15 min at each end
        const double perHour = ribbonScroll_->viewport()->width() / (24.0 + kPadHours);
        pxPerHour_ = qMax(8, int(perHour));
        applyRibbonZoom();
        const qint64 start = viewMidnight();
        const int pad = qMax(1, int(pxPerHour_ * (kPadHours / 2.0)));
        QTimer::singleShot(0, this, [this, start, pad] {
            ribbonScroll_->horizontalScrollBar()->setValue(qMax(0, ribbon_->xFor(start) - pad));
            dayHeader_->setOffset(ribbonScroll_->horizontalScrollBar()->value());
        });
    }

    void goToday()
    {
        viewDay_ = todayString();
        searchMode_ = false;
        timelineSig_.clear();
        refreshTimeline();
        fitDayToWindow();
        statusBar()->showMessage(QString("today, %1 px per hour").arg(pxPerHour_), 3000);
    }

    void toggleFitDay()
    {
        if (fit_) {
            fit_ = false;
            pxPerHour_ = 60;
            applyRibbonZoom();
            centreOn(viewMidnight());
            return;
        }
        fitDayToWindow();
    }

    qint64 viewMidnight() const
    {
        const QDate d = QDate::fromString(viewDay_.isEmpty() ? todayString() : viewDay_, "yyyy-MM-dd");
        return QDateTime(d.isValid() ? d : QDate::currentDate(), QTime(0, 0)).toSecsSinceEpoch();
    }

    void centreOn(qint64 t)
    {
        const int target = ribbon_->xFor(t) - ribbonScroll_->viewport()->width() / 2;
        ribbonScroll_->horizontalScrollBar()->setValue(qMax(0, target));
    }

    // The day selector: which days have frames, newest first. Rebuilt on a
    // content signature, because an entry count froze the labels once.
    void refreshDays()
    {
        QDir fdir(framesDir());
        const auto days = fdir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        QVector<int> counts(days.size());
        QString daySig;
        for (int i = 0; i < days.size(); ++i) {
            counts[i] = QDir(framesDir() + "/" + days.at(i))
                            .entryList({"*.jpg"}, QDir::Files).size();
            daySig += days.at(i) + ':' + QString::number(counts.at(i)) + ';';
        }
        if (daySig == daySig_)
            return;
        daySig_ = daySig;
        const QString keep = dayCombo_->currentData().toString();
        QSignalBlocker block(dayCombo_);   // rebuilding must not be read as "user picked a day"
        dayCombo_->clear();
        for (int i = days.size() - 1; i >= 0; --i) {
            const int n = counts.at(i);
            // Two spaces keep the date off the frame. The item's data is still the
            // bare day, so nothing that reads currentData() is affected.
            // The two leading spaces keep the date off the frame (a combo does not
            // honour padding under Breeze); the count left the label because the pane
            // header already reads "Frames today — 2026-12-11 (135)".
            Q_UNUSED(n);
            addComboItem(dayCombo_, days.at(i), days.at(i));
        }
        const int idx = dayCombo_->findData(keep.isEmpty() ? viewDay_ : keep);
        if (idx >= 0)
            dayCombo_->setCurrentIndex(idx);
    }

    QLabel *stateLabel_ = nullptr;
    QAction *menuFramesAct_ = nullptr;
    QAction *menuCollagesAct_ = nullptr;
    QLabel *framesTitle_ = nullptr;
    QLabel *timelineTitle_ = nullptr;
    QLabel *hoverLabel_ = nullptr;
    QListWidget *framesList_ = nullptr;
    QComboBox *dayCombo_ = nullptr;
    QLineEdit *searchEdit_ = nullptr;
    QPushButton *searchBtn_ = nullptr;
    QPushButton *clearBtn_ = nullptr;
    QLabel *searchHint_ = nullptr;
    QString viewDay_;          // the day on screen; today unless a result jumped elsewhere
    QString searchQuery_;
    bool searchMode_ = false;
    int searchHits_ = 0;
    QLineEdit *labelEdit_ = nullptr;
    QString labelPath_;
    QLineEdit *slotEdit_ = nullptr;
    QString slotDay_;
    bool slotCancelled_ = false;
    qint64 slotStart_ = 0;
    qint64 slotEnd_ = 0;
    int slotId_ = -1;
    QPushButton *filterAll_ = nullptr;
    QPushButton *filterNotes_ = nullptr;
    FilmStrip *film_ = nullptr;
    QWidget *noteRow_ = nullptr;
    QLineEdit *noteTitle_ = nullptr;
    QPushButton *suggestBtn_ = nullptr;
    QPushButton *createNoteBtn_ = nullptr;
    QWidget *slideRow_ = nullptr;
    QLabel *slideLabel_ = nullptr;
    QLineEdit *slideSentence_ = nullptr;
    QPushButton *annotateBtn_ = nullptr;
    QPushButton *paragraphBtn_ = nullptr;
    QString noteParagraph_;
    QHash<QString, QString> sentences_;
    bool updatingSlide_ = false;
    QPointer<AnnotateWindow> annotateWin_;
    QPointer<SlidePicker> picker_;
    QVBoxLayout *previewLay_ = nullptr;
    QHBoxLayout *previewHeadLay_ = nullptr;

    QLabel *statusCapture_ = nullptr;
    QPushButton *statusDay_ = nullptr;
    QLabel *statusWidth_ = nullptr;
    QPushButton *statusSel_ = nullptr;
    QPushButton *clearSetBtn_ = nullptr;
    QPushButton *cropBtn_ = nullptr;
    QWidget *cropRow_ = nullptr;
    QLabel *cropInfo_ = nullptr;
    QPushButton *saveCropBtn_ = nullptr;
    QPushButton *saveCopyBtn_ = nullptr;
    QPushButton *cancelCropBtn_ = nullptr;
    QPushButton *editBtn_ = nullptr;
    QWidget *editRow_ = nullptr;
    QLabel *editCount_ = nullptr;
    QPushButton *editAllBtn_ = nullptr;
    QPushButton *editInvertBtn_ = nullptr;
    QPushButton *editDeleteBtn_ = nullptr;
    QPushButton *editCancelBtn_ = nullptr;
    bool editMode_ = false;
    bool syncingEdit_ = false;
    int pendingCurrentRow_ = -1;      // where the cursor goes when the list is rebuilt
    QAction *actNotesDir_ = nullptr;
    QString titleStem_ = "Frames today";
    QString framesTitleBase_;
    QSplitter *split_ = nullptr;
    QWidget *searchLeft_ = nullptr;
    bool applyingSplit_ = false;
    Pane pane_ = Pane::Frames;
    QHash<QString, QString> collageSummary_;   // day -> hand-written summary
    int collageCount_ = -1;
    QDateTime collageDbMtime_;
    QSet<QString> collageBuilding_;            // days being rendered right now
    QString labelDay_;                         // set when renaming a collage row
    bool labelIsCollage_ = false;
    QHash<QString, QStringList> frameMeta_;   // path -> label, url, note, changed
    QString metaDay_;                         // which day frameMeta_ describes
    int filterMode_ = 0;                      // 0 = all frames, 1 = annotated only
    int openTasks_ = 0;
    FramePreview *preview_ = nullptr;
    QTimer *playTimer_ = nullptr;
    double playFps_ = 1.0;
    bool playing_ = false;
    QPushButton *prevBtn_ = nullptr;
    QPushButton *playBtn_ = nullptr;
    QPushButton *nextBtn_ = nullptr;
    QComboBox *speedCombo_ = nullptr;
    QPushButton *revBtn_ = nullptr;
    int playDir_ = 1;
    Ribbon *ribbon_ = nullptr;
    DayStripHeader *dayHeader_ = nullptr;
    QScrollArea *ribbonScroll_ = nullptr;
    QVector<RibbonDay> ribbonDays_;
    int pxPerHour_ = 60;
    bool fit_ = false;
    bool centred_ = false;
    QString videoSig_;
    QString daySig_;
    QString timelineSig_;
    bool followTail_ = true;
    QSystemTrayIcon *tray_ = nullptr;
    QLocalServer *server_ = nullptr;
    QAction *actStart_ = nullptr;
    QAction *actPause_ = nullptr;
    QAction *actStop_ = nullptr;
    QAction *actFrames_ = nullptr;
    QAction *actTasks_ = nullptr;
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
    QString searchText;
    QString noteText;
    QString slotSpec;
    QString slotStateSpec;
    QString slotSelectSpec;
    QString paneSpec;
    QString daySpec;
    QString framesWidthSpec;
    QString ribbonClickSpec;
    QString previewDragSpec;
    bool ribbonClickDbl = false;
    QString zoomSpec;
    QString labelSpec;
    bool labelEditOnly = false;
    bool noteGiven = false;
    QString filterGiven;
    bool searchGiven = false;
    bool wantTasks = false;
    bool wantCollage = false;
    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromUtf8(argv[i]);
        if (a == "--tasks") {
            wantTasks = true;
        } else if (a == "--collage") {
            wantCollage = true;
        } else if (a.startsWith("--filter=")) {
            filterGiven = a.mid(QString("--filter=").size());
        } else if (a == "--label-edit") {
            labelEditOnly = true;
        } else if (a.startsWith("--label=")) {
            labelSpec = a.mid(QString("--label=").size());
        } else if (a == "--label" && i + 1 < argc) {
            labelSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--zoom=")) {
            zoomSpec = a.mid(QString("--zoom=").size());
        } else if (a.startsWith("--preview-drag=")) {
            previewDragSpec = a.mid(QString("--preview-drag=").size());
        } else if (a.startsWith("--ribbon-click=")) {
            ribbonClickSpec = a.mid(QString("--ribbon-click=").size());
        } else if (a.startsWith("--ribbon-dclick=")) {
            ribbonClickSpec = a.mid(QString("--ribbon-dclick=").size());
            ribbonClickDbl = true;
        } else if (a.startsWith("--frames-width=")) {
            framesWidthSpec = a.mid(QString("--frames-width=").size());
        } else if (a == "--frames-width" && i + 1 < argc) {
            framesWidthSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--day=")) {
            daySpec = a.mid(QString("--day=").size());
        } else if (a == "--day" && i + 1 < argc) {
            daySpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--slot-select=")) {
            slotSelectSpec = a.mid(QString("--slot-select=").size());
        } else if (a == "--slot-select" && i + 1 < argc) {
            slotSelectSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--pane=")) {
            paneSpec = a.mid(QString("--pane=").size());
        } else if (a == "--pane" && i + 1 < argc) {
            paneSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--slot-state=")) {
            slotStateSpec = a.mid(QString("--slot-state=").size());
        } else if (a == "--slot-state" && i + 1 < argc) {
            slotStateSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--slot=")) {
            slotSpec = a.mid(QString("--slot=").size());
        } else if (a == "--slot" && i + 1 < argc) {
            slotSpec = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--note=")) {
            noteGiven = true;
            noteText = a.mid(QString("--note=").size());
        } else if (a == "--note" && i + 1 < argc) {
            noteGiven = true;
            noteText = QString::fromUtf8(argv[++i]);
        } else if (a.startsWith("--search=")) {
            searchGiven = true;
            searchText = a.mid(QString("--search=").size());
        } else if (a == "--search") {
            searchGiven = true;
            if (i + 1 < argc && !QString::fromUtf8(argv[i + 1]).startsWith("--"))
                searchText = QString::fromUtf8(argv[++i]);
        }
    }
    const bool dbg = qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG");
    auto trace = [dbg](const char *m) { if (dbg) fprintf(stderr, "daylapse-gui: %s\n", m); };
    if (!headless) {
        trace("connecting to running instance");
        QLocalSocket probe;
        // A launcher that arrives while the panel is still constructing, or just
        // after one was killed (the socket file survives a SIGKILL), must not
        // steal the role: retry briefly before deciding nobody is home.
        bool connected = false;
        for (int attempt = 0; attempt < 8 && !connected; ++attempt) {
            probe.connectToServer(ipcSocketPath());
            trace("connect attempted");
            connected = probe.waitForConnected(400);
            if (!connected) {
                probe.abort();
                QThread::msleep(250);
            }
        }
        if (connected) {
            const bool askHide = argc > 1 && QString::fromUtf8(argv[1]) == "--hidden";
            if (wantTasks) {
                trace("sending tasks");
                probe.write("tasks");
            } else if (labelEditOnly) {
                probe.write("label-edit");
            } else if (!labelSpec.isEmpty()) {
                probe.write(QString("label\t" + labelSpec).toUtf8());
            } else if (!zoomSpec.isEmpty()) {
                probe.write(QString("zoom\t" + zoomSpec).toUtf8());
            } else if (!previewDragSpec.isEmpty()) {
                probe.write(QString("preview-drag\t" + previewDragSpec).toUtf8());
            } else if (!ribbonClickSpec.isEmpty()) {
                probe.write(QString(ribbonClickDbl ? "ribbon-dclick\t" : "ribbon-click\t")
                            .toUtf8() + ribbonClickSpec.toUtf8());
            } else if (!framesWidthSpec.isEmpty()) {
                probe.write(QString("frames-width\t" + framesWidthSpec).toUtf8());
            } else if (!daySpec.isEmpty()) {
                probe.write(QString("day\t" + daySpec).toUtf8());
            } else if (!slotSelectSpec.isEmpty()) {
                probe.write(QString("slot-select\t" + slotSelectSpec).toUtf8());
            } else if (!paneSpec.isEmpty()) {
                probe.write(QString("pane\t" + paneSpec).toUtf8());
            } else if (!slotStateSpec.isEmpty()) {
                probe.write(QString("slot-state\t" + slotStateSpec).toUtf8());
            } else if (!slotSpec.isEmpty()) {
                trace("sending slot");
                probe.write(QString("slot\t" + slotSpec).toUtf8());
            } else if (noteGiven) {
                trace("sending note");
                probe.write(QString("note\t" + noteText).toUtf8());
            } else if (!filterGiven.isEmpty()) {
                trace("sending filter");
                probe.write(QString("filter\t" + filterGiven).toUtf8());
            } else if (wantCollage) {
                trace("sending collage");
                probe.write("collage");
            } else if (searchGiven && searchText.isEmpty()) {
                trace("sending clear");
                probe.write("clear");
            } else if (!searchText.isEmpty()) {
                trace("sending search");
                probe.write(QString("search\t" + searchText).toUtf8());
            } else {
                trace(askHide ? "sending hide" : "sending show");
                probe.write(askHide ? "hide" : "show");
            }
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

    if (qEnvironmentVariableIsSet("DAYLAPSE_GUI_DEBUG")) {
        int a = 0, b = 0;
        QString lbl;
        const bool ok = parseSlotRange(QStringLiteral("06:00 - 06:30 testing slot"), &a, &b, &lbl);
        fprintf(stderr, "slot range parse: %s %02d:%02d..%02d:%02d label=%s\n",
                ok ? "ok" : "failed", a / 60, a % 60, b / 60, b % 60, qPrintable(lbl));
    }

    MainWindow w;

    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromUtf8(argv[i]);
        if (a.startsWith("--action="))
            return w.performAction(a.mid(QString("--action=").size()));
    }

    if (!searchText.isEmpty())
        w.searchFor(searchText);
    else if (wantTasks)
        w.openTasks();
    else if (noteGiven)
        w.openNote(noteText);
    else if (!slotSpec.isEmpty())
        w.openSlot(slotSpec);
    else if (!slotStateSpec.isEmpty())
        w.openSlotState(slotStateSpec);
    else if (!paneSpec.isEmpty())
        w.openPane(paneSpec);
    else if (!slotSelectSpec.isEmpty())
        w.selectSlot(slotSelectSpec);
    else if (!daySpec.isEmpty())
        w.openDay(daySpec);
    else if (!framesWidthSpec.isEmpty())
        w.setFramesWidth(framesWidthSpec.toInt());
    else if (!ribbonClickSpec.isEmpty())
        w.probeRibbon(ribbonClickSpec, ribbonClickDbl);
    else if (!previewDragSpec.isEmpty())
        w.probePreviewDrag(previewDragSpec);
    else if (!zoomSpec.isEmpty())
        w.openZoom(zoomSpec);
    else if (!labelSpec.isEmpty())
        w.renameCurrent(labelSpec);
    else if (labelEditOnly)
        w.renameOpen();
    else if (!filterGiven.isEmpty())
        w.openFilter(filterGiven);
    else if (wantCollage)
        w.openCollage();
    else if (argc > 1 && QString(argv[1]) == "--hidden")
        w.hide();
    else
        w.show();
    // The splitter has no width until the first layout pass, so this waits for it.
    QTimer::singleShot(120, &w, [&w] { w.applyFramesWidth(); });

    if (!w.trayAvailable())
        fprintf(stderr, "no system tray on this desktop; the window still works\n");

    return app.exec();
}
