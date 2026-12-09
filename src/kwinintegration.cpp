// SPDX-FileCopyrightText: 2026 KMag contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "kwinintegration.h"

#include <QCoreApplication>
#include <QCursor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusUnixFileDescriptor>
#include <QDeadlineTimer>
#include <QDir>
#include <QGuiApplication>
#include <QLoggingCategory>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(KMAG_KWIN, "org.kde.kmag.kwin", QtWarningMsg)

static const QString s_kwinService = QStringLiteral("org.kde.KWin");
static const QString s_trackerPath = QStringLiteral("/KWinTracker");
static const QString s_trackerInterface = QStringLiteral("org.kde.kmag.KWinTracker");

// The script runs inside KWin and pushes cursor and window geometry updates to
// us. Cursor updates are throttled to one outstanding D-Bus call at a time so
// high frequency mice do not flood the bus. If KMag goes away without
// unloading the script (e.g. it crashed), the script unloads itself.
static const char s_scriptTemplate[] = R"JS(
const service = "%1";
const path = "%2";
const iface = "%3";
const scriptName = "%4";
const ownPid = %5;

let cursorBusy = false;
let cursorDirty = false;
let busySince = 0;
let checkingAlive = false;

// Called when a cursor update did not get a reply for a while: either KMag is
// gone or merely busy.
function checkAlive() {
    if (checkingAlive) {
        return;
    }
    checkingAlive = true;
    callDBus("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", service,
             function (alive) {
        checkingAlive = false;
        if (alive) {
            cursorBusy = false;
            sendCursor();
        } else {
            callDBus("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript", scriptName);
        }
    });
}

function sendCursor() {
    if (cursorBusy) {
        cursorDirty = true;
        if (Date.now() - busySince > 5000) {
            checkAlive();
        }
        return;
    }
    cursorBusy = true;
    cursorDirty = false;
    busySince = Date.now();
    const p = workspace.cursorPos;
    callDBus(service, path, iface, "updateCursor", p.x + "," + p.y, function () {
        cursorBusy = false;
        if (cursorDirty) {
            sendCursor();
        }
    });
}

function sendWindow(w) {
    const g = w.clientGeometry;
    callDBus(service, path, iface, "updateWindow",
             [Math.round(g.x), Math.round(g.y), Math.round(g.width), Math.round(g.height)].join(","));
}

function track(w) {
    if (w.pid !== ownPid || !w.normalWindow) {
        return;
    }
    sendWindow(w);
    w.frameGeometryChanged.connect(function () { sendWindow(w); });
}

workspace.cursorPosChanged.connect(sendCursor);
workspace.windowAdded.connect(track);
workspace.windowList().forEach(track);
sendCursor();
)JS";

KWinIntegration::KWinIntegration(QObject *parent)
  : QObject(parent)
{
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!bus.registerObject(s_trackerPath, this, QDBusConnection::ExportScriptableSlots)) {
    qCWarning(KMAG_KWIN) << "Could not register D-Bus object" << s_trackerPath;
    return;
  }
  loadScript();
}

KWinIntegration::~KWinIntegration()
{
  unloadScript();
  QDBusConnection::sessionBus().unregisterObject(s_trackerPath);
}

bool KWinIntegration::isWaylandSession()
{
  // Also true for XWayland clients, which cannot grab Wayland windows either
  return QGuiApplication::platformName().startsWith(QLatin1String("wayland"))
      || qgetenv("XDG_SESSION_TYPE") == "wayland";
}

bool KWinIntegration::isNeeded()
{
  if (!isWaylandSession())
    return false;
  QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
  return bus && bus->isServiceRegistered(s_kwinService);
}

QPoint KWinIntegration::cursorPos() const
{
  return m_haveCursor ? m_cursorPos : QCursor::pos();
}

void KWinIntegration::loadScript()
{
  QDBusConnection bus = QDBusConnection::sessionBus();
  m_scriptName = QStringLiteral("kmag-tracker-%1").arg(QCoreApplication::applicationPid());

  const QString script = QString::fromLatin1(s_scriptTemplate)
                           .arg(bus.baseService(), s_trackerPath, s_trackerInterface, m_scriptName)
                           .arg(QCoreApplication::applicationPid());

  m_scriptFile.setFileTemplate(QDir::tempPath() + QStringLiteral("/kmag-XXXXXX.js"));
  if (!m_scriptFile.open() || m_scriptFile.write(script.toUtf8()) < 0 || !m_scriptFile.flush()) {
    qCWarning(KMAG_KWIN) << "Could not write KWin script" << m_scriptFile.errorString();
    return;
  }

  // Remove a script with the same name that may be left over from a crashed
  // process with the same pid (should not happen, but be safe)
  bus.call(QDBusMessage::createMethodCall(s_kwinService, QStringLiteral("/Scripting"),
                                          QStringLiteral("org.kde.kwin.Scripting"), QStringLiteral("unloadScript"))
           << m_scriptName);

  QDBusMessage load = QDBusMessage::createMethodCall(s_kwinService, QStringLiteral("/Scripting"),
                                                     QStringLiteral("org.kde.kwin.Scripting"), QStringLiteral("loadScript"));
  load << m_scriptFile.fileName() << m_scriptName;
  const QDBusMessage reply = bus.call(load);
  if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) {
    qCWarning(KMAG_KWIN) << "Could not load KWin script:" << reply.errorMessage();
    return;
  }
  const int id = reply.arguments().constFirst().toInt();
  if (id < 0) {
    qCWarning(KMAG_KWIN) << "KWin refused to load the tracker script";
    return;
  }
  m_scriptLoaded = true;

  QDBusMessage run = QDBusMessage::createMethodCall(s_kwinService, QStringLiteral("/Scripting/Script%1").arg(id),
                                                    QStringLiteral("org.kde.kwin.Script"), QStringLiteral("run"));
  bus.asyncCall(run);
}

void KWinIntegration::unloadScript()
{
  if (!m_scriptLoaded)
    return;
  m_scriptLoaded = false;
  QDBusMessage unload = QDBusMessage::createMethodCall(s_kwinService, QStringLiteral("/Scripting"),
                                                       QStringLiteral("org.kde.kwin.Scripting"), QStringLiteral("unloadScript"));
  unload << m_scriptName;
  QDBusConnection::sessionBus().call(unload, QDBus::Block, 1000);
}

void KWinIntegration::updateCursor(const QString &pos)
{
  const QStringList parts = pos.split(QLatin1Char(','));
  if (parts.size() != 2)
    return;
  m_cursorPos = QPoint(parts[0].toInt(), parts[1].toInt());
  m_haveCursor = true;
  Q_EMIT cursorMoved(m_cursorPos);
}

void KWinIntegration::updateWindow(const QString &geometry)
{
  const QStringList parts = geometry.split(QLatin1Char(','));
  if (parts.size() != 4)
    return;
  m_windowGeometry = QRect(parts[0].toInt(), parts[1].toInt(), parts[2].toInt(), parts[3].toInt());
  qCDebug(KMAG_KWIN) << "Window geometry" << m_windowGeometry;
}

void KWinIntegration::grab(const QRect &rect)
{
  if (m_pending || rect.isEmpty())
    return;

  int fds[2];
  if (pipe2(fds, O_CLOEXEC) != 0) {
    Q_EMIT grabFailed(QString::fromLocal8Bit(strerror(errno)));
    return;
  }

  QDBusMessage msg = QDBusMessage::createMethodCall(s_kwinService, QStringLiteral("/org/kde/KWin/ScreenShot2"),
                                                    QStringLiteral("org.kde.KWin.ScreenShot2"), QStringLiteral("CaptureArea"));
  const QVariantMap options{
    {QStringLiteral("include-cursor"), false},
    {QStringLiteral("native-resolution"), false},
  };
  msg << rect.x() << rect.y() << uint(rect.width()) << uint(rect.height()) << options
      << QVariant::fromValue(QDBusUnixFileDescriptor(fds[1]));
  // QDBusUnixFileDescriptor duplicated the write end, we no longer need ours.
  close(fds[1]);

  const int readFd = fds[0];
  m_pending = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(msg), this);
  connect(m_pending, &QDBusPendingCallWatcher::finished, this, [this, readFd, rect](QDBusPendingCallWatcher *watcher) {
    grabFinished(watcher, readFd, rect);
  });
}

static bool readAll(int fd, char *data, qsizetype size)
{
  // KWin writes the image from a worker thread after replying, so poll with a timeout
  // instead of blocking forever in case something goes wrong on its side.
  QDeadlineTimer deadline(2000);
  qsizetype done = 0;
  while (done < size) {
    pollfd pfd{fd, POLLIN, 0};
    const int ret = poll(&pfd, 1, int(deadline.remainingTime()));
    if (ret < 0 && errno == EINTR)
      continue;
    if (ret <= 0)
      return false;
    const ssize_t n = read(fd, data + done, size - done);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    done += n;
  }
  return true;
}

void KWinIntegration::grabFinished(QDBusPendingCallWatcher *watcher, int readFd, const QRect &rect)
{
  watcher->deleteLater();
  m_pending = nullptr;

  QDBusPendingReply<QVariantMap> reply = *watcher;
  if (reply.isError()) {
    close(readFd);
    qCWarning(KMAG_KWIN) << "ScreenShot2 failed:" << reply.error().name() << reply.error().message();
    Q_EMIT grabFailed(reply.error().message());
    return;
  }

  const QVariantMap result = reply.value();
  const int width = result.value(QStringLiteral("width")).toInt();
  const int height = result.value(QStringLiteral("height")).toInt();
  const int stride = result.value(QStringLiteral("stride")).toInt();
  const auto format = QImage::Format(result.value(QStringLiteral("format")).toUInt());
  if (result.value(QStringLiteral("type")).toString() != QLatin1String("raw") || width <= 0 || height <= 0
      || stride <= 0 || format == QImage::Format_Invalid) {
    close(readFd);
    Q_EMIT grabFailed(QStringLiteral("Unexpected screenshot result from KWin"));
    return;
  }

  QImage image(width, height, format);
  if (image.bytesPerLine() != stride) {
    // Should not happen with KWin's formats, but read via a temporary buffer if it does.
    QByteArray buffer(qsizetype(stride) * height, Qt::Uninitialized);
    const bool ok = readAll(readFd, buffer.data(), buffer.size());
    close(readFd);
    if (!ok) {
      Q_EMIT grabFailed(QStringLiteral("Could not read screenshot data"));
      return;
    }
    image = QImage(reinterpret_cast<const uchar *>(buffer.constData()), width, height, stride, format).copy();
  } else {
    const bool ok = readAll(readFd, reinterpret_cast<char *>(image.bits()), image.sizeInBytes());
    close(readFd);
    if (!ok) {
      Q_EMIT grabFailed(QStringLiteral("Could not read screenshot data"));
      return;
    }
  }

  // With fractional/HiDPI scaling KWin may hand back more pixels than requested.
  if (image.size() != rect.size())
    image = image.scaled(rect.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

  Q_EMIT frameGrabbed(image, rect);
}

#include "moc_kwinintegration.cpp"
