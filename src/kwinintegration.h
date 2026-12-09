// SPDX-FileCopyrightText: 2026 KMag contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef KWININTEGRATION_H
#define KWININTEGRATION_H

#include <QImage>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QTemporaryFile>

class QDBusPendingCallWatcher;

/**
 * Screen grabbing and global cursor tracking on Plasma Wayland.
 *
 * Wayland clients can neither read the screen contents nor query the global
 * pointer position, so QScreen::grabWindow() and QCursor::pos() do not work
 * there. This class talks to KWin instead:
 *
 *  - Screen contents are captured via the org.kde.KWin.ScreenShot2 D-Bus
 *    interface. KWin only allows this for executables whose desktop file
 *    lists the interface in X-KDE-DBUS-Restricted-Interfaces.
 *  - A small KWin script is loaded which reports the global cursor position
 *    and the geometry of KMag's own main window back to us over D-Bus.
 */
class KWinIntegration : public QObject
{
  Q_OBJECT
  Q_CLASSINFO("D-Bus Interface", "org.kde.kmag.KWinTracker")

public:
  explicit KWinIntegration(QObject *parent = nullptr);
  ~KWinIntegration() override;

  /// True when running in a Wayland session (natively or via XWayland).
  static bool isWaylandSession();

  /// True when running in a Wayland session with KWin, i.e. when this class should be used.
  static bool isNeeded();

  /// Global cursor position (falls back to QCursor::pos() until KWin reported one).
  QPoint cursorPos() const;

  /// Global geometry of KMag's main window contents, or a null rect if unknown.
  QRect windowGeometry() const { return m_windowGeometry; }

  /// True while a screenshot request is in flight.
  bool isBusy() const { return m_pending != nullptr; }

  /// Asynchronously capture @p rect (global, logical coordinates).
  /// Emits either frameGrabbed() or grabFailed().
  void grab(const QRect &rect);

Q_SIGNALS:
  void frameGrabbed(const QImage &image, const QRect &rect);
  void grabFailed(const QString &reason);
  void cursorMoved(const QPoint &pos);

public Q_SLOTS:
  // Called by the KWin script over D-Bus.
  Q_SCRIPTABLE void updateCursor(const QString &pos);
  Q_SCRIPTABLE void updateWindow(const QString &geometry);

private:
  void loadScript();
  void unloadScript();
  void grabFinished(QDBusPendingCallWatcher *watcher, int readFd, const QRect &rect);

  QTemporaryFile m_scriptFile;
  QString m_scriptName;
  bool m_scriptLoaded = false;
  bool m_haveCursor = false;
  QPoint m_cursorPos;
  QRect m_windowGeometry;
  QDBusPendingCallWatcher *m_pending = nullptr;
};

#endif // KWININTEGRATION_H
