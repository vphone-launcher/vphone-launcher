// vphone: the app. Without arguments its window; --phone ID: with that phone chosen; ios ...: the command. A second start only tells the first what to show.
#include "phone.h"
#include "screen.h"
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickImageProvider>
#include <QQuickStyle>
#include <QQuickWindow>
#include <qpa/qwindowsysteminterface.h>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif
QQuickImageProvider *icons(); bool graphics();
// For tests (VPHONE_TEST=1, or a name of its own for a second one): grab WINDOW FILE, click WINDOW X Y, press WINDOW BUTTON, type WINDOW TEXT, key WINDOW LINUXKEY, wheel WINDOW X Y BY, hover WINDOW X Y, size WINDOW W H, light WINDOW 0|1, folder PATH, run PHONE PATH, count PHONE (pictures shown, pictures drawn). WINDOW is a part of its title, X and Y are in its points.
static Phones *g_phones; static QObject *g_top;
static void click(QQuickWindow *q, QPointF at) { QMouseEvent d(QEvent::MouseButtonPress, at, q->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, {}); QCoreApplication::sendEvent(q, &d); QTimer::singleShot(60, q, [q, at] { QMouseEvent u(QEvent::MouseButtonRelease, at, q->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, {}); QCoreApplication::sendEvent(q, &u); }); }
static QQuickItem *button(QQuickItem *i, const QString &name) { if (!i->isVisible()) return nullptr; const auto all = i->childItems(); for (auto k = all.crbegin(); k != all.crend(); ++k) if (QQuickItem *f = button(*k, name)) return f; return i->inherits("QQuickAbstractButton") && i->isEnabled() && (i->property("text") == name || i->property("hint") == name || i->property("modelData") == name) ? i : nullptr; }
static QByteArray test(const QStringList &a) {
    for (QWindow *w : QGuiApplication::topLevelWindows()) if (auto *q = qobject_cast<QQuickWindow *>(w); q && q->isVisible() && a.size() > 2 && q->title().contains(a[1])) {
        if (a[0] == "grab") return q->grabWindow().save(a[2]) ? "ok" : "not saved";
        if (a[0] == "click" && a.size() > 3) { click(q, {a[2].toDouble(), a[3].toDouble()}); return "ok"; }
        if (a[0] == "press") { QQuickItem *b = button(q->contentItem(), a[2]); if (!b) return "no such button"; click(q, b->mapToScene(QPointF(b->width() / 2, b->height() / 2))); return "ok"; }
        if (a[0] == "key") { const int n = a[2].toInt(); for (auto t : {QEvent::KeyPress, QEvent::KeyRelease}) { QKeyEvent k(t, a.value(3).toInt(), {}, n + 8, 0, 0); QCoreApplication::sendEvent(q, &k); } return "ok"; }
        if (a[0] == "wheel" && a.size() > 4) { const QPointF at(a[2].toDouble(), a[3].toDouble()); QWheelEvent k(at, q->mapToGlobal(at), {}, {0, a[4].toInt()}, Qt::NoButton, {}, Qt::NoScrollPhase, false); QCoreApplication::sendEvent(q, &k); return "ok"; }
        if (a[0] == "hover" && a.size() > 3) { const QPointF at(a[2].toDouble(), a[3].toDouble()); QWindowSystemInterface::handleMouseEvent(q, at, q->mapToGlobal(at), Qt::NoButton, Qt::NoButton, QEvent::MouseMove); return "ok"; }
        if (a[0] == "size" && a.size() > 3) { q->resize(a[2].toInt(), a[3].toInt()); return "ok"; } if (a[0] == "light") { QMetaObject::invokeMethod(g_top, "light", Q_ARG(QVariant, a[2] == "1")); return "ok"; }
        if (a[0] == "type" && q->activeFocusItem()) { q->activeFocusItem()->setProperty("text", a[2]); return "ok"; } }
    if (a[0] == "folder" && a.size() > 1) { g_phones->moveTo(a[1]); return "ok"; }
    if (a[0] == "run" && a.size() > 2) if (Phones *l = g_phones) if (Phone *p = l->find(a[1])) { p->run(a[2]); return "ok"; }
    if (a[0] == "count" && a.size() > 1) if (Phone *p = g_phones->find(a[1]); p && p->boot) return QByteArray::number(g_shown.load()) + " " + QByteArray::number(p->boot->screen()->seq);
    return "no such window or command"; }
int main(int c, char **v) {
#ifdef _WIN32
    const QString user = qEnvironmentVariable("USERNAME");
    if (c > 1 && !strcmp(v[1], "--has-vulkan")) TerminateProcess(GetCurrentProcess(), graphics() ? 0 : 1);      // at once, before a recorder does more
#else
    const QString user = QString::number(getuid());
    if (c > 1 && !strcmp(v[1], "ios")) { v[1] = strdup(((qEnvironmentVariableIsEmpty("VPHONE_HOME") ? QFileInfo("/proc/self/exe").canonicalPath() + "/.." : qEnvironmentVariable("VPHONE_HOME")) + "/ios").toUtf8().constData()); execv(v[1], v + 1); perror(v[1]); return 1; }   // the command, for packages that are one file
#endif
    QGuiApplication app(c, v); app.setApplicationName("vphone"); app.setOrganizationName("vphone"); app.setDesktopFileName("vphone-launcher"); QStringList a = app.arguments().mid(1); const QString own = qEnvironmentVariable("VPHONE_TEST"), name = "vphone-" + user + (own.size() > 1 ? "-" + own : "");      // VPHONE_TEST=NAME: apart from the window that may be open
    if (QLocalSocket s; s.connectToServer(name), s.waitForConnected(300)) { s.write(a.join('\n').toUtf8() + '\0'); s.waitForBytesWritten(1000); s.waitForReadyRead(5000); const QByteArray r = s.readAll(); if (!r.isEmpty() && r != "ok") fprintf(stderr, "%s\n", r.constData()); return r != "ok"; }
    if (a.size() && !a[0].startsWith("--")) { fprintf(stderr, "vphone is not running\n"); return 1; }
    QQuickStyle::setStyle("Basic"); qmlRegisterType<ScreenItem>("vphone", 1, 0, "ScreenItem"); qmlRegisterUncreatableType<Phone>("vphone", 1, 0, "Phone", ""); Phones phones; g_phones = &phones; QQmlApplicationEngine e; e.addImageProvider("icon", icons()); e.rootContext()->setContextProperty("phones", &phones);
    const QString q = qEnvironmentVariable("VPHONE_QML"); e.load(q.isEmpty() ? QUrl("qrc:/app/App.qml") : QUrl::fromLocalFile(q + "/App.qml")); if (e.rootObjects().isEmpty()) return 1; QObject *top = g_top = e.rootObjects().first();
    auto show = [&](const QStringList &a) -> QByteArray { if (a.size() && !a[0].startsWith("--") && !a[0].isEmpty()) return qEnvironmentVariableIsSet("VPHONE_TEST") ? test(a) : "what is that?"; const int i = a.indexOf("--phone"); if (i >= 0 && i + 1 < a.size()) { Phone *p = phones.find(a[i + 1]); if (!p) return "no such phone"; QMetaObject::invokeMethod(top, "showPhone", Q_ARG(QVariant, QVariant::fromValue(p))); } else QMetaObject::invokeMethod(top, "showManager"); return "ok"; };
    QLocalServer::removeServer(name); QLocalServer server; server.setSocketOptions(QLocalServer::UserAccessOption); server.listen(name);
    QObject::connect(&server, &QLocalServer::newConnection, &app, [&] { QLocalSocket *s = server.nextPendingConnection(); QObject::connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater); auto go = [&show, s] { if (!s->property("done").toBool() && s->peek(65536).contains('\0')) { s->setProperty("done", true); QByteArray b = s->readAll(); b.truncate(b.indexOf('\0')); s->write(show(QString::fromUtf8(b).split('\n'))); s->flush(); s->disconnectFromServer(); } }; QObject::connect(s, &QLocalSocket::readyRead, s, go); go(); });
    if (const QByteArray r = show(a); r != "ok") { fprintf(stderr, "%s\n", r.constData()); return 1; } return app.exec();
}
