#include "phone.h"
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QLibrary>
#include <QUrl>
#include <QVersionNumber>
#include <memory>
#include <chrono>
#ifdef __linux__
#include <sys/statfs.h>
#include <unistd.h>
#endif
static QString os_of(const QString &model) { return model.startsWith("iPad") ? "iPadOS" : "iOS"; }            // what Apple calls the system of an iPad

static bool linked(const QString &f) { const QFileInfo i(f); return i.isSymLink() || i.isJunction(); }

// ---- a running boot --------------------------------------------------------------------------------------------------------
static QByteArray contents(const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
std::shared_ptr<Boot> Boot::open(const QString &dir) {
    const QList<QByteArray> l = contents(dir + "/boot").split('\n'); if (l.size() < 2) return {}; const QList<QByteArray> n = l[1].split(' '); if (n.size() < 4) return {};
    auto b = std::make_shared<Boot>(); b->path = QString::fromUtf8(l[0]); b->pid = region_owner(b->path); if (!b->pid) return {};
    b->from = n[0].toULongLong(); b->atScreen = n[1].toULongLong(); b->atInput = n[2].toULongLong(); b->atNear = n[3].toULongLong();
    if (!region_open(b->mem, b->path, b->pid)) return {}; b->base = b->mem.base; b->size = b->mem.size; return b->screen() && b->input() ? b : nullptr; }
Boot::~Boot() { region_close(mem); }
void Boot::put(uint32_t kind, uint32_t a, uint32_t b, uint32_t flags, float x, float y) const {
    Input *in = input(); if (!in) return; const uint64_t t = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); const uint32_t w = in->wr; in->ev[w % Input::N] = {t / 1000 * 24 + t % 1000 * 24 / 1000, kind, a, b, flags, x, y};
    __atomic_store_n(&in->wr, w + 1, __ATOMIC_SEQ_CST); region_wake(mem, &in->wr, there(&in->wr)); }

// ---- what an app says ------------------------------------------------------------------------------------------------------
void Lines::add(const QString &kind, const QString &text) {
    if (all.size() >= 6000) { beginRemoveRows({}, 0, 999); all.remove(0, 1000); endRemoveRows(); }
    beginInsertRows({}, all.size(), all.size()); all.append({QTime::currentTime().toString("hh:mm:ss"), kind, text}); endInsertRows(); }
void Lines::clear() { beginResetModel(); all.clear(); endResetModel(); }

// ---- one phone -------------------------------------------------------------------------------------------------------------
Phone::Phone(const QString &d, const QString &i, QObject *parent) : QObject(parent), dir(d), id(i) { proxy.setSourceModel(&lines); proxy.setFilterRole(Lines::Text); proxy.setFilterCaseSensitivity(Qt::CaseInsensitive); look(false);
    clock.setInterval(1000); connect(&clock, &QTimer::timeout, this, [this] { recorded++; emit recordedChanged(); }); }
Phone::~Phone() { cut = true; if (camera.joinable()) camera.join(); quit = true; if (watcher.joinable()) watcher.join(); if (child) { child->disconnect(this); interrupt(child); child->waitForFinished(2000); } }
static QProcess *command(QObject *parent, const QStringList &args) {
    auto *p = new QProcess(parent); QProcessEnvironment e = QProcessEnvironment::systemEnvironment(); e.insert("PYTHONUNBUFFERED", "1"); e.remove("IOSRUN_DEVICE"); p->setProcessEnvironment(e); p->setProcessChannelMode(QProcess::MergedChannels); p->setStandardInputFile(QProcess::nullDevice());
    command_of(p, Phones::root(), args); return p; }
static QString reason(const QByteArray &out) { const QStringList l = QString::fromUtf8(out).split('\n', Qt::SkipEmptyParts); for (auto i = l.crbegin(); i != l.crend(); ++i) if (i->startsWith("ios: ")) return i->mid(5); return l.isEmpty() ? QObject::tr("no reason was given") : l.last(); }
void Phone::ios(QStringList args, std::function<void(int, const QString &)> done, std::function<void(const QString &)> line) {
    QProcess *p = command(this, QStringList{"-d", id} + args); auto all = std::make_shared<QByteArray>(); if (line) connect(p, &QProcess::readyRead, this, [p, all, line] { while (p->canReadLine()) { const QByteArray l = p->readLine(); *all += l; line(QString::fromUtf8(l).trimmed()); } });
    connect(p, &QProcess::finished, this, [this, p, done, all](int code, QProcess::ExitStatus) { const QByteArray o = *all + p->readAll(); p->deleteLater(); if (code) emit problem(name + ": " + reason(o)); if (done) done(code, QString::fromUtf8(o)); }); p->start(); }

// A thread sleeps until the phone has drawn, so an idle phone costs nothing here and a new picture is shown at once.
void Phone::watch() {
    quit = true; if (watcher.joinable()) watcher.join(); quit = false; if (!boot) return;
    watcher = std::thread([this, b = boot] { uint32_t was = 0; const Screen *s = b->screen(); if (!s) return; auto *w = (uint32_t *)&s->seq; 
        while (!quit) { const uint32_t n = __atomic_load_n(w, __ATOMIC_ACQUIRE); if (n != was) { was = n; emit frame(); } region_wait(b->mem, w, b->there(w), n, 200); } }); }
void Phone::look(bool apps_too) {
    bool news = false; const QJsonObject j = QJsonDocument::fromJson(contents(dir + "/device.json")).object();
    if (const QString n = j["name"].toString(), s = j["model"].toString() + ", " + os_of(j["model"].toString()) + " " + j["ios"].toString(); !n.isEmpty() && (n != name || s != system)) { name = n; system = s; news = true; }
    if (const bool s = j.contains("slim"); s != slim) { slim = s; news = true; }
    if (const int x = j["width"].toInt(), y = j["height"].toInt(); x && y && (x != wide || y != tall)) { wide = x; tall = y; machine = j["machine"].toString(); corner = j["corner"].toDouble(0.055); island = j["island"].toInt(); news = true; }
    if (boot && region_owner(boot->path) != boot->pid) { boot.reset(); watch(); emit frame(); news = true; }
    if (!boot && (boot = Boot::open(dir))) { watch(); emit frame(); news = true; }
    if (boot) { if (const double m = boot_memory(boot->pid); qAbs(m - memory) > 0.05) { memory = m; news = true; } const Screen *s = boot->screen(); if (const bool d = s && s->off; d != dark) { dark = d; news = true; } } else if (memory || dark) { memory = 0; dark = false; news = true; }
    if (const int a = j["turn"].toInt(); a != turned) { turned = a; news = true; }
    if (const int a = boot ? contents(dir + "/fold").trimmed().toInt() : 0; a != angle) { angle = a; unfolded = a >= 90; news = true; }
    if (!boot && !prefs.isEmpty()) { prefs.clear(); emit prefsChanged(); } if (!boot && recorded >= 0 && !cut) record();
    if (news) emit changed();
    if (apps_too && !asking) { asking = true; QProcess *p = command(this, {"-d", id, "apps", "--json"});
        connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus) { asking = false; const QByteArray o = p->readAll(); p->deleteLater(); if (code || o == seen) return; seen = o; apps = QJsonDocument::fromJson(o).array().toVariantList(); emit appsChanged(); }); p->start(); } }
void Phone::start() { if (on() || !busy.isEmpty()) return; busy = "starting"; emit changed(); ios({"start", "--no-window"}, [this](int code, const QString &) { busy.clear(); doing.clear(); look(true); emit changed(); auto f = std::move(whenOn); whenOn = {}; if (!code && f) f(); }, [this](const QString &l) { if (busy == "starting" && !l.startsWith("ios: ")) { doing = l; emit changed(); } }); }
void Phone::stop() { if (!busy.isEmpty()) return; end(); busy = "stopping"; emit changed(); ios({"stop"}, [this](int, const QString &) { QTimer::singleShot(700, this, [this] { busy.clear(); look(true); emit changed(); if (whenOn && !on()) start(); }); }); }
void Phone::restart() { whenOn = [] {}; stop(); }

// ---- the app being worked on -----------------------------------------------------------------------------------------------
void Phone::end() { next = {}; if (child) interrupt(child); }
void Phone::follow(const QStringList &args) {                          // one at a time: the one before lets go first
    if (child) { interrupt(child); next = [this, args] { follow(args); }; return; }
    lines.clear(); rest.clear(); phase = args[0] == "run" ? "building" : "running"; emit followChanged(); QProcess *p = child = command(this, QStringList{"-d", id} + args);
    connect(p, &QProcess::readyRead, this, [this, p] { rest += p->readAll(); for (qsizetype i; (i = rest.indexOf('\n')) >= 0; rest.remove(0, i + 1)) take(QString::fromUtf8(rest.left(i))); });
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus) { if (!rest.isEmpty()) take(QString::fromUtf8(rest)); rest.clear(); p->deleteLater(); child = nullptr; phase = phase == "crashed" ? phase : code ? "failed" : "ended"; emit followChanged(); look(true); if (auto f = std::move(next)) { next = {}; f(); } }); p->start(); }
void Phone::take(const QString &raw) {
    QString s = raw; while (s.endsWith('\r')) s.chop(1);                    // Windows' end of a line; one inside it means that the line starts anew
    s = s.mid(s.lastIndexOf('\r') + 1); QString kind = phase == "building" ? "tool" : "app"; if (s.contains("\x1b[31m") || s.contains("\x1b[33merror")) kind = "error"; else if (s.startsWith("\x1b[2m")) kind = "dim";
    static const QRegularExpression colour("\x1b\\[[0-9;]*m"); s.remove(colour); if (s.trimmed().isEmpty()) return; if (s.startsWith("ios: ")) { s = s.mid(5); kind = "error"; }
    if (s.contains(" runs as process ")) { phase = "running"; kind = "tool"; look(true); emit followChanged(); } else if (kind == "error" && s.endsWith(" crashed")) phase = "crashed"; else if (s == current + " ended" || s.endsWith(" goes on")) kind = "tool"; lines.add(kind, s); }
void Phone::run(const QString &path) {
    if (path.isEmpty()) return; current = path.section('/', -1, -1, QString::SectionSkipEmpty); bundle.clear(); source = path; auto go = [this, path] { follow({"run", path}); };
    if (state() == "on") return go(); whenOn = go; lines.clear(); phase = "building"; lines.add("tool", tr("Turning the phone on first")); emit followChanged(); start(); }
void Phone::open(const QString &b, const QString &title) { current = title; bundle = b; source.clear(); for (const QVariant &a : apps) if (a.toMap()["id"] == b) source = a.toMap()["from"].toString(); auto go = [this, b] { follow({"open", b, "--follow"}); }; if (state() == "on") return go(); whenOn = go; emit followChanged(); start(); }
void Phone::again() { if (!source.isEmpty()) run(source); else if (!bundle.isEmpty()) open(bundle, current); }
void Phone::closeApp(const QString &b) { ios({"close", b}, [this](int, const QString &) { look(true); }); }
void Phone::stopCurrent() { if (phase == "building") return end(); for (const QVariant &v : apps) { const QVariantMap a = v.toMap(); if (a["id"] == bundle || (!source.isEmpty() && a["from"].toString() == QFileInfo(source).canonicalFilePath())) return closeApp(a["id"].toString()); } end(); }
void Phone::debug(const QString &what, bool attach) { if (attach) ios({"debug", "--window", "--attach", what}); else ios({"debug", "--window", what}); }
void Phone::removeApp(const QString &b) { ios({"remove", b}, [this](int, const QString &) { look(true); }); }
void Phone::showFiles(const QString &b) { ios({"files", b}, [this](int code, const QString &o) { if (!code) QDesktopServices::openUrl(QUrl::fromLocalFile(o.trimmed().section('\n', -1))); }); }
void Phone::showDisk() { QDesktopServices::openUrl(QUrl::fromLocalFile(dir + "/data/var/mobile")); }
void Phone::press(int usage) { if (auto b = boot) { b->put(2, 12u << 16 | usage, 1, 0, 0, 0); QTimer::singleShot(60, this, [b, usage] { b->put(2, 12u << 16 | usage, 0, 0, 0, 0); }); } }
void Phone::picture() {
    const Screen *s = boot ? boot->screen() : nullptr; const uchar *p = s ? boot->at<uchar>(s->px[s->slot]) : nullptr; if (!p || !s->w) return; const QImage i = QImage(p, s->w, s->h, s->stride, QImage::Format_RGB32).transformed(QTransform().rotate(lies())).copy();
    const QString f = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + "/" + name + QDateTime::currentDateTime().toString(" yyyy-MM-dd hh.mm.ss") + ".png"; if (i.save(f)) emit note(tr("Saved to %1").arg(f)); else emit problem(tr("The picture could not be saved to %1").arg(f)); }
void Phone::askPrefs() { if (!boot || busy == "starting" || reading) return; reading = true; QProcess *p = command(this, {"-d", id, "set", "--json"}); connect(p, &QProcess::finished, this, [this, p, was = turn](int code, QProcess::ExitStatus) { reading = false; const auto m = QJsonDocument::fromJson(p->readAll()).object().toVariantMap(); p->deleteLater(); if (!code && !m.isEmpty() && m != prefs && was == turn) { prefs = m; emit prefsChanged(); } }); p->start(); }
void Phone::setPref(const QString &n, const QVariant &v) { if (!boot || prefs.value(n) == v) return; prefs[n] = v; turn++; emit prefsChanged(); ios({"set", n, v.typeId() == QMetaType::Bool ? v.toBool() ? "on" : "off" : v.toString()}, [this](int code, const QString &) { turn++; if (code) askPrefs(); }); }
// A video: ffmpeg gets each new picture, with the time it came, and the last one once more at the end.
void Phone::record() {
    if (recorded >= 0) { cut = true; return; } const Screen *s = boot ? boot->screen() : nullptr; if (!s || !s->w) return; if (QStandardPaths::findExecutable("ffmpeg").isEmpty()) { emit problem(tr("Videos need the program ffmpeg, which is not installed")); return; }
    QString d = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation); if (!QDir().mkpath(d)) d = QDir::homePath(); const QString f = d + "/" + name + QDateTime::currentDateTime().toString(" yyyy-MM-dd hh.mm.ss") + ".mp4";
    const QStringList a{"-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgr0", "-s", QString("%1x%2").arg(s->w).arg(s->h), "-use_wallclock_as_timestamps", "1", "-i", "-", "-vf", QString(lies() == 90 ? "transpose=1," : lies() == 180 ? "hflip,vflip," : lies() == 270 ? "transpose=2," : "") + "scale=trunc(iw/2)*2:trunc(ih/2)*2:out_color_matrix=bt709:out_range=tv", "-pix_fmt", "yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-fps_mode", "vfr", "-preset", "veryfast", "-crf", "20", "-movflags", "+faststart", f};
    if (camera.joinable()) camera.join(); cut = false; recorded = 0; clock.start(); emit recordedChanged();
    camera = std::thread([this, b = boot, a, f, w = s->w, h = s->h] {
        QProcess p; p.setProcessChannelMode(QProcess::MergedChannels); p.start("ffmpeg", a); bool ok = p.waitForStarted(5000); uint32_t was = 0; const Screen *s = b->screen();
        auto one = [&] { const char *px = s->w == w && s->h == h ? b->at<char>(s->px[s->slot]) : nullptr; if (!px) return; for (uint32_t y = 0; y < h; y++) p.write(px + size_t(y) * s->stride, size_t(w) * 4); while (p.bytesToWrite() > 0) if (!p.waitForBytesWritten(5000)) { ok = false; return; } };
        while (ok && !cut) { if (const uint32_t n = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE); n != was) { was = n; one(); } QThread::usleep(15000); }
        if (ok) one(); p.closeWriteChannel(); ok = p.waitForFinished(60000) && !p.exitCode() && ok; const QString why = reason(p.readAll());
        QMetaObject::invokeMethod(this, [this, ok, f, why] { clock.stop(); recorded = -1; emit recordedChanged(); if (ok) emit note(tr("Saved to %1").arg(f)); else emit problem(tr("The video failed: %1").arg(why)); }, Qt::QueuedConnection); }); }
void Phone::fold(const QString &to) { if (!boot || folding) return; folding = true; ios({"fold", !to.isEmpty() ? to : unfolded ? "closed" : "open"}, [this](int, const QString &) { folding = false; look(false); }); }
void Phone::rotate(const QString &to) { if (!boot || folding) return; folding = true; ios({"turn", to}, [this](int, const QString &) { folding = false; look(false); }); }
void Phone::copyLines() { QString o; for (const Line &l : lines.all) o += l.time + "  " + l.text + "\n"; QGuiApplication::clipboard()->setText(o); emit note(tr("Copied %1 lines").arg(lines.all.size())); }
void Phone::rename(const QString &to) { if (to.trimmed().isEmpty() || to.trimmed() == name) return; QProcess *p = command(this, {"rename", id, to.trimmed()}); connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus) { if (code) emit problem(reason(p->readAll())); p->deleteLater(); look(false); emit changed(); }); p->start(); }

// ---- all of them -----------------------------------------------------------------------------------------------------------
static QString usual() { return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/vphone-launcher"; }
QString Phones::data(bool again) {                                           // as `ios` has it: beside the program in a git checkout, else in ~/.local/share
    static QString r; if (r.isEmpty() || again) { r = qEnvironmentVariable("VPHONE_LAUNCHER_DATA"); if (r.isEmpty()) r = QFile::exists(root() + "/.git") ? root() : usual(); if (const QString c = QFileInfo(r).canonicalFilePath(); !c.isEmpty()) r = c; } return r; }
QString Phones::root() { static const QString r = [] { const QString e = qEnvironmentVariable("VPHONE_HOME"); if (!e.isEmpty()) return e; QDir d(QCoreApplication::applicationDirPath() + "/.."); if (!d.exists("ios")) d.cd(".."); return d.canonicalPath(); }(); return r; }
Phones::Phones(QObject *parent) : QObject(parent) {
    newest(); look(); if (clean.isEmpty()) check(); connect(&timer, &QTimer::timeout, this, &Phones::look); timer.start(1000); }
void Phones::newest() {                                                      // the clean phone that `ios create` copies
    kinds.clear(); QHash<QString, QString> inches; for (const auto &m : QJsonDocument::fromJson(contents(root() + "/firmware/models.json")).array()) inches[m.toObject()["machine"].toString()] = m.toObject()["inches"].toString();
    QJsonArray all = QJsonDocument::fromJson(contents(root() + "/firmware/versions.json")).object()["systems"].toArray(); QSet<QString> ids; QSet<QString> good; for (const auto &v : all) { ids << v.toObject()["id"].toString(); if (v.toObject()["tested"].toBool()) good << v.toObject()["build"].toString(); }   // good: an iOS that runs here, if on another model
    for (const QString &i : QDir(data() + "/systems").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) if (QJsonObject j = QJsonDocument::fromJson(contents(data() + "/systems/" + i + "/new/device.json")).object(); !j.isEmpty() && !ids.contains(i)) { j["id"] = i; all << j; }   // made from a file with a version that is not in the list
    QSet<QString> here; for (const auto &v : all) if (QFile::exists(data() + "/systems/" + v.toObject()["id"].toString() + "/new/device.json")) here << v.toObject()["build"].toString(); const bool shares = shares_at(data());
    QStringList order; QHash<QString, QVariantList> of; QHash<QString, QString> size; for (const auto &v : all) { const QJsonObject o = v.toObject(); const QString m = o["model"].toString(); if (!of.contains(m)) order << m; size[m] = inches.value(o["machine"].toString());
        of[m] << QVariantMap{{"id", o["id"].toString()}, {"ios", o["ios"].toString()}, {"tested", o["tested"].toBool()}, {"near", good.contains(o["build"].toString())}, {"space", !shares ? 32 : here.contains(o["build"].toString()) ? 9 : 24}, {"ready", QFile::exists(data() + "/systems/" + o["id"].toString() + "/new/device.json")}}; }
    auto has = [&](const QString &m, const char *k) { for (const auto &v : of[m]) if (v.toMap()[k].toBool()) return true; return false; };
    for (const QString &m : order) kinds << QVariantMap{{"model", m}, {"os", os_of(m)}, {"pad", m.startsWith("iPad")}, {"inches", size[m]}, {"folds", m.contains("Duo")}, {"tested", has(m, "tested")}, {"ready", has(m, "ready")}, {"versions", of[m]}};
    if (wanted.isEmpty() && !order.isEmpty()) want(order[0]);
    QVersionNumber best; QStringList f{data() + "/root/base/device.json"}; for (const QString &i : QDir(data() + "/systems").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) f << data() + "/systems/" + i + "/new/device.json";
    for (const QString &i : f) { const QJsonObject j = QJsonDocument::fromJson(contents(i)).object(); const QVersionNumber v = QVersionNumber::fromString(j["ios"].toString()); if (!j.isEmpty() && v >= best) { best = v; clean = os_of(j["model"].toString()) + " " + j["ios"].toString() + ", " + j["model"].toString(); } } }
void Phones::outside() {                                                     // a setup that was started in a terminal
    if (getting) return; const QJsonObject j = QJsonDocument::fromJson(contents(data() + "/setup.json")).object();
    if (setup_runs(j["pid"].toInt())) { const QString s = j["step"].toString(), m = j["model"].toString(), i = j["ios"].toString(); const double n = j["part"].toDouble(-1); if (elsewhere && s == step && n == part && (m.isEmpty() || m == wanted)) return;
        elsewhere = true; step = s; part = n; if (!m.isEmpty()) wanted = m; if (!i.isEmpty()) wantedIos = i; emit setupChanged(); }
    else if (elsewhere) { elsewhere = false; step.clear(); part = -1; newest(); emit setupChanged(); } }
void Phones::want(const QString &model, const QString &version) {             // without a version: what is here, else what was tested, if on another model, else the newest
    if (getting || elsewhere) return; QString v = version; for (const char *k : {"ready", "tested", "near", "ios"}) for (const auto &x : kinds) if (const QVariantMap m = x.toMap(); m["model"] == model) for (const auto &y : m["versions"].toList()) if (const QVariantMap i = y.toMap(); v.isEmpty() && (i[k].toBool() || !strcmp(k, "ios"))) v = i["ios"].toString();
    if (model != wanted || v != wantedIos) { wanted = model; wantedIos = v; emit setupChanged(); } }
void Phones::setup(const QString &file) {
    if (getting || elsewhere) return; QStringList a{"setup"}; if (file.isEmpty()) a << wanted << "--ios" << wantedIos; else a << file << "--model" << wanted; QProcess *p = getting = command(this, a); 
#ifdef __linux__
    p->setChildProcessModifier([] { setsid(); });
#endif
    step = tr("Asking Apple for the files"); part = -1; emit setupChanged(); auto all = std::make_shared<QByteArray>();
    connect(p, &QProcess::readyRead, this, [this, p, all] {
        while (p->canReadLine()) { const QByteArray l = p->readLine(); *all += l; const QString t = QString::fromUtf8(l).trimmed(); static const QRegularExpression pc("(\\d+) %(?:, (\\d+ min left))?$"); const auto m = pc.match(t);
            if (m.hasMatch()) { part = m.captured(1).toDouble() / 100; step = t.section(':', 0, 0) + (m.captured(2).isEmpty() ? QString() : ", " + m.captured(2)); } else if (!l.startsWith(' ') && !t.isEmpty() && t[0].isUpper()) { step = t; part = -1; } }
        emit setupChanged(); });
    connect(p, &QProcess::finished, this, [this, p, all](int code, QProcess::ExitStatus s) { *all += p->readAll(); p->deleteLater(); getting = nullptr; step.clear(); part = -1; newest(); emit setupChanged(); emit setupDone(code || s != QProcess::NormalExit ? stopped ? QString() : reason(*all) : QString()); stopped = false; }); p->start(); }
void Phones::stopSetup() { if (getting) { stopped = true; interrupt_all(getting); } }
Phone *Phones::find(const QString &id) const { for (Phone *p : list) if (p->id == id) return p; return nullptr; }
void Phones::lookFirst() {                                                 // it is in systems/NAME/new.part until it is ready, and starts twice there
    QString d; if (!step.isEmpty()) for (const QFileInfo &i : QDir(data() + "/systems").entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) if (const QString n = i.filePath() + "/new.part"; QFile::exists(n + "/boot")) d = n;
    if (first && (step.isEmpty() || !QFile::exists(first->dir + "/device.json"))) { first->deleteLater(); first = nullptr; emit setupChanged(); }
    if (!first && !d.isEmpty()) { first = new Phone(d, "", this); first->first = true; emit setupChanged(); } else if (first) first->look(false); }
void Phones::look() {
    lookFirst();
    const QString d = data() + "/devices"; QStringList now; for (const QString &i : QDir(d).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) if (QFile::exists(d + "/" + i + "/device.json")) now << i;
    bool news = false; for (qsizetype i = list.size(); i--;) if (!now.contains(list[i]->id)) { list.takeAt(i)->deleteLater(); news = true; }
    for (const QString &i : now) if (!find(i)) { list << new Phone(d + "/" + i, i, this); news = true; }
    if (news) { std::sort(list.begin(), list.end(), [](Phone *a, Phone *b) { return a->name.localeAwareCompare(b->name) < 0; }); emit listChanged(); }
    for (Phone *p : list) p->look(beat % 3 == 0 || news); outside(); beat++; }
void Phones::ios(const QStringList &args, std::function<void(const QString &)> done) {
    working = true; copied = -1; doing.clear(); left.clear(); emit workingChanged(); QProcess *p = command(this, args); auto all = std::make_shared<QByteArray>();
    connect(p, &QProcess::readyRead, this, [this, p, all] { while (p->canReadLine()) { const QByteArray l = p->readLine(); static const QRegularExpression pc("^  .*: (\\d+) %(?:, (.*?))?\\s*$"); if (const auto m = pc.match(QString::fromUtf8(l)); m.hasMatch()) { copied = m.captured(1).toInt(); left = m.captured(2); emit workingChanged(); } else { *all += l; doing = QString::fromUtf8(l).trimmed(); emit workingChanged(); } } });
    connect(p, &QProcess::finished, this, [this, p, done, all](int code, QProcess::ExitStatus) { working = false; copied = -1; doing.clear(); left.clear(); emit workingChanged(); const QByteArray o = *all + p->readAll(); p->deleteLater(); look(); if (code) emit problem(reason(o)); else if (done) done(QString::fromUtf8(o)); }); p->start(); }
void Phones::create(const QString &name, const QString &from, const QString &model, const QString &version, bool slim) { QStringList a{"create", name}; if (slim) a << "--slim"; if (!from.isEmpty()) a << "--from" << from; else if (!model.isEmpty()) { a << "--model" << model; if (!version.isEmpty()) a << "--ios" << version; } ios(a, [this](const QString &o) { static const QRegularExpression r("-d (\\S+) start"); emit made(r.match(o).captured(1)); }); }
void Phones::remove(Phone *p) { if (p) ios({"delete", p->id, "--yes"}, {}); }
QString Phones::free(const QString &name) const { QString n = name; for (int i = 2;; i++) { bool used = false; for (Phone *p : list) used |= p->name.compare(n, Qt::CaseInsensitive) == 0; if (!used) return n; n = name + " " + QString::number(i); } }

// ---- this computer: what phones need of it, and where they are kept --------------------------------------------------------------
void Phones::copy(const QString &t) { QGuiApplication::clipboard()->setText(t); }
void Phones::show(const QString &f) { QDesktopServices::openUrl(QUrl::fromLocalFile(f)); }
double Phones::room() const { return room_at(data()); }
bool Phones::movable() const { return !getting && !elsewhere && data() != root() && qEnvironmentVariableIsEmpty("VPHONE_LAUNCHER_DATA") && QDir(data() + "/systems").isEmpty() && QDir(data() + "/devices").isEmpty(); }
void Phones::moveTo(const QString &to) {                               // the usual place becomes a link, which the command follows too
    if (!movable() || to.isEmpty()) return; const QString at = to.endsWith("/vphone-launcher") ? to : to + "/vphone-launcher", u = usual(); if (at == u) { if (linked(u)) unlink_folder(u); QDir().mkpath(u); data(true); emit folderChanged(); return; }
    if (!QDir().mkpath(at)) return emit problem(tr("%1 cannot be written to").arg(to)); if (linked(u)) unlink_folder(u); else for (const char *d : {"/systems", "/devices", "/cache", ""}) QDir().rmdir(u + d);
    QDir().mkpath(QFileInfo(u).path()); if (QFileInfo::exists(u) || !link_folder(at, u)) return emit problem(tr("There are files in %1 already").arg(u)); data(true); emit folderChanged(); }
bool Phones::portable() const {
#ifdef _WIN32
    return false;                                                                // install.sh is for Linux
#endif
    return data() != root() && QFile::exists(root() + "/install.sh") && root() != QFileInfo(QDir::homePath() + "/.local/lib/vphone-launcher").canonicalFilePath(); }
void Phones::install() { auto *p = new QProcess(this); p->setProcessChannelMode(QProcess::MergedChannels); connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus) { const QString o = QString::fromUtf8(p->readAll()).trimmed(); p->deleteLater(); if (code) emit problem(o.section('\n', 0, 5)); else emit note(tr("vPhone Launcher is in your app launcher now, and the command ios can be used")); }); p->start(root() + "/install.sh", QStringList()); }
// The graphics cards that Vulkan offers, not counting one that is only the processor. Asked by hand, since only this needs Vulkan here.
bool graphics() {
#ifdef _WIN32
    QLibrary l("vulkan-1");
#else
    QLibrary l("vulkan", 1);
#endif
    using F = int (*)(...); auto create = (F)l.resolve("vkCreateInstance"), list = (F)l.resolve("vkEnumeratePhysicalDevices"), about = (F)l.resolve("vkGetPhysicalDeviceProperties"); if (!create || !list || !about) return false;
    struct { int type = 1; const void *next = nullptr; int flags = 0; const void *app = nullptr; uint32_t layers = 0; const void *l = nullptr; uint32_t more = 0; const void *m = nullptr; } info; void *vk = nullptr; if (create(&info, nullptr, &vk) || !vk) return false;
    uint32_t n = 16; void *card[16]; bool ok = false; if (list(vk, &n, card) >= 0) for (uint32_t i = 0; i < n; i++) { alignas(16) uint32_t p[1024] = {}; about(card[i], p); ok |= p[4] != 4; } return ok; }
void Phones::check() {
    if (!checking.isEmpty()) return; checking = tr("Looking at this computer"); emit needsChanged();
    auto *t = QThread::create([this] {
        QVariantList bad; QStringList want; auto miss = [&](const QString &name, const QString &note) { bad << QVariantMap{{"name", name}, {"note", note}}; };
        for (const char *f : {"avx2", "f16c"}) if (!processor_has(f)) { miss(tr("A newer processor"), tr("This one has no %1, which phones need. Most PCs since 2013 have it.").arg(QString(f).toUpper())); break; }
#ifdef _WIN32
        QProcess python; command_of(&python, root(), {}); if (python.program().isEmpty()) miss("Python", tr("Runs the commands behind this app."));
        // by a process of its own: Windows loads game recorders (OBS, Overwolf) into every program that asks Vulkan, and they crash one that opens its window at that moment
        QProcess cards; QProcessEnvironment e = QProcessEnvironment::systemEnvironment(); for (const char *v : {"DISABLE_VULKAN_OBS_CAPTURE", "DISABLE_VULKAN_OW_OBS_CAPTURE_V2", "DISABLE_VULKAN_OW_OVERLAY_LAYER_V2", "DISABLE_RTSS_LAYER", "DISABLE_VK_LAYER_VALVE_steam_overlay_1"}) e.insert(v, "1"); cards.setProcessEnvironment(e); cards.start(QCoreApplication::applicationFilePath(), {"--has-vulkan"}); const bool none = cards.waitForFinished(15000) && cards.exitStatus() == QProcess::NormalExit && cards.exitCode() == 1;
        if (none) miss(tr("A graphics card with Vulkan"), tr("Phones draw with it. Install the newest driver from the maker of your card."));
        QStringList c;
#else
        const char *manager = nullptr; for (const char *m : {"pacman", "apt-get", "dnf", "zypper"}) if (!manager && !QStandardPaths::findExecutable(m).isEmpty()) manager = m; const bool arch = manager && !strcmp(manager, "pacman"), suse = manager && !strcmp(manager, "zypper");
        struct Tool { const char *file, *what, *package; }; QList<Tool> tools{{"python3", "Python", arch ? "python" : "python3"}, {"pasta", "passt", "passt"}, {"fusermount3", "FUSE", "fuse3"}, {"setsid", "util-linux", "util-linux"}, {"nsenter", "util-linux", "util-linux"}, {"pgrep", "procps", arch ? "procps-ng" : "procps"}};
        struct statfs s; QString d = data(); while (statfs(QFile::encodeName(d).constData(), &s) && d.size() > 1) d = QFileInfo(d).path(); if (uint32_t(s.f_type) == 0x9123683e) tools << Tool{"btrfs", "btrfs-progs", suse ? "btrfsprogs" : "btrfs-progs"};
        const QMap<QString, QString> why{{"python", tr("Runs the commands behind this app.")}, {"passt", tr("Brings phones onto the internet.")}, {"fuse3", tr("Opens Apple's disk images.")}, {"btrfs-progs", tr("Makes new phones without copying their files.")}};
        for (const Tool &x : tools) if (QStandardPaths::findExecutable(x.file).isEmpty() && !want.contains(x.package)) { want << x.package; miss(x.what, why.value(suse && !strncmp(x.package, "btrfs", 5) ? "btrfs-progs" : QString(x.package).startsWith("python") ? "python" : x.package, tr("A part of the system that is missing here."))); }
        if (QStandardPaths::findExecutable("systemd-run").isEmpty()) miss("systemd", tr("Phones run as services of your session, which systemd starts."));
        if (!QFile::exists("/dev/fuse")) miss("/dev/fuse", tr("The kernel's FUSE is not there."));
        QProcess p; p.setProcessChannelMode(QProcess::MergedChannels); if (!QStandardPaths::findExecutable("unshare").isEmpty()) { p.start("unshare", {"-Ur", "true"}); if (!p.waitForFinished(5000) || p.exitCode()) miss(tr("User namespaces"), tr("Your system does not let programs make them, and phones live in one. On Ubuntu this allows it until the next start: sudo sysctl kernel.apparmor_restrict_unprivileged_userns=0")); }
        QStringList files, lost; for (const char *f : {"iosrun", "view", "aeafs", "apfsfuse", "lib/libreims_vgpu_c.so"}) files << root() + "/build/" + f; p.start("ldd", files); p.waitForFinished(8000);
        for (const QByteArray &l : p.readAll().split('\n')) if (l.contains("not found")) if (const QString n = l.contains("GLIBC") ? tr("a newer glibc") : QString::fromUtf8(l.trimmed().split(' ').first()); !lost.contains(n)) lost << n; if (!lost.isEmpty()) miss(tr("Libraries"), lost.join(", "));
        if (!graphics()) miss(tr("A graphics card with Vulkan"), tr("Phones draw with it. Install the Vulkan driver of your card: vulkan-radeon, vulkan-intel or nvidia-utils on Arch, mesa-vulkan-drivers elsewhere."));
        QStringList c; if (manager && !want.isEmpty()) c = (arch ? QStringList{"pacman", "-S", "--needed", "--noconfirm"} : suse ? QStringList{"zypper", "-n", "install"} : QStringList{manager, "install", "-y"}) + want;
#endif
        QMetaObject::invokeMethod(this, [this, bad, c] { needs = bad; packages = c; cure = c.isEmpty() ? QString() : "sudo " + c.join(' '); checking.clear(); emit needsChanged(); }); });
    connect(t, &QThread::finished, t, &QObject::deleteLater); t->start(); }
void Phones::mend() {                                                  // the system asks for the password itself
    if (packages.isEmpty() || !checking.isEmpty()) return; if (QStandardPaths::findExecutable("pkexec").isEmpty()) return emit problem(tr("Run this in a terminal: %1").arg(cure)); checking = tr("Installing"); emit needsChanged(); auto *p = new QProcess(this); p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus) { const QByteArray o = p->readAll(); p->deleteLater(); checking.clear(); if (code && code != 126) emit problem(tr("That did not work: %1").arg(reason(o))); check(); }); p->start("pkexec", packages); }
