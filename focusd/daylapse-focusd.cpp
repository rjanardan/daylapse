// daylapse-focusd — records which window is active, so the archive knows the
// application and document even when OCR misses them.
//
// The KWin script `daylapse-focus` calls org.daylapse.Focus.Note(class, title)
// on every window activation. This daemon appends that to focus.log:
//
//     epoch<TAB>window-class<TAB>window-title
//
// Repeated identical activations are dropped, so the log stays small. The
// indexer joins it against frame timestamps; the GUI uses it for session apps.
//
// build: g++ -O2 -std=c++20 focusd/daylapse-focusd.cpp \
//          $(pkg-config --cflags --libs Qt6DBus Qt6Core) -o daylapse-focusd
//
// No Q_OBJECT and no moc: QDBusVirtualObject takes the message directly.

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTextStream>
#include <csignal>

namespace {

const char *kService = "org.daylapse.Focus";
const char *kPath = "/Focus";
const char *kIface = "org.daylapse.Focus";
const qint64 kMaxBytes = 5 * 1024 * 1024;

QString dataDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/daylapse";
}

QString focusLog() { return dataDir() + "/focus.log"; }

class FocusService : public QDBusVirtualObject
{
public:
    QString introspect(const QString &path) const override
    {
        if (path != kPath && path != "/")
            return QString();
        return QStringLiteral(
                   "<interface name=\"org.daylapse.Focus\">"
                   "<method name=\"Note\">"
                   "<arg name=\"windowClass\" type=\"s\" direction=\"in\"/>"
                   "<arg name=\"windowTitle\" type=\"s\" direction=\"in\"/>"
                   "</method>"
                   "</interface>");
    }

    bool handleMessage(const QDBusMessage &msg, const QDBusConnection &conn) override
    {
        if (msg.member() != QLatin1String("Note"))
            return false;

        const QStringList args = msg.arguments().isEmpty()
                                     ? QStringList()
                                     : [&] {
                                           QStringList out;
                                           for (const QVariant &v : msg.arguments())
                                               out << v.toString();
                                           return out;
                                       }();

        const QString cls = args.value(0).trimmed();
        const QString title = args.value(1).trimmed();
        if (!cls.isEmpty() || !title.isEmpty())
            append(cls, title);
        if (msg.type() == QDBusMessage::MethodCallMessage)
            conn.send(msg.createReply());
        return true;
    }

private:
    static void append(const QString &cls, const QString &title)
    {
        static QString lastCls;
        static QString lastTitle;
        static qint64 lastWrite = 0;
        const qint64 now = QDateTime::currentSecsSinceEpoch();

        // Same window still in front: nothing to record. A title that changes
        // (new tab, unsaved-buffer marker) is worth recording, so compare both.
        if (cls == lastCls && title == lastTitle && now - lastWrite < 300)
            return;

        QDir().mkpath(dataDir());
        const QString path = focusLog();
        QFileInfo fi(path);
        if (fi.size() > kMaxBytes) {
            QFile::remove(path + ".1");
            QFile::rename(path, path + ".1");
        }

        QFile f(path);
        if (!f.open(QIODevice::Append | QIODevice::Text))
            return;
        QTextStream out(&f);
        out << now << '\t' << cls << '\t' << QString(title).replace('\t', ' ').replace('\n', ' ')
            << '\n';
        lastCls = cls;
        lastTitle = title;
        lastWrite = now;
    }
};

volatile std::sig_atomic_t g_stop = 0;
void onSignal(int) { g_stop = 1; }

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("daylapse-focusd");

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QTextStream(stderr) << "daylapse-focusd: no session bus\n";
        return 1;
    }

    FocusService service;
    if (!bus.registerVirtualObject(kPath, &service)) {
        QTextStream(stderr) << "daylapse-focusd: cannot register " << kPath << "\n";
        return 1;
    }
    if (!bus.registerService(kService)) {
        // Another instance already owns the name: not an error worth failing on.
        QTextStream(stderr) << "daylapse-focusd: " << kService
                            << " already owned, exiting\n";
        return 0;
    }

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    QTextStream(stdout) << "daylapse-focusd: listening on " << kService << " -> "
                        << focusLog() << "\n";
    return app.exec();
}
