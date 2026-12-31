// One phone, and the list of them, as the app's screens see them. What a phone does is asked of the `ios` command; its picture and its input
// go straight through the shared region of its boot.
#pragma once
#include "../../src/screen.h"
#include "system.h"
#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSortFilterProxyModel>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <functional>
#include <memory>
#include <thread>

// The shared region of a running boot, mapped wherever there is room: its own pointers count from another address.
struct Boot {
    static std::shared_ptr<Boot> open(const QString &dir); ~Boot();
    char *base = nullptr; size_t size = 0; uint64_t from = 0; size_t atScreen = 0, atInput = 0, atNear = 0; int pid = 0; QString path; Region mem;
    uint64_t there(const void *p) const { return (const char *)p - base + from; }
    template <class T> T *at(uint64_t p) const { return p >= from && p < from + size ? reinterpret_cast<T *>(base + (p - from)) : nullptr; }
    Screen *screen() const { auto *s = at<Screen>(*reinterpret_cast<uint64_t *>(base + atScreen)); return s && s->magic == kScreenMagic ? s : nullptr; }
    Input *input() const { return at<Input>(*reinterpret_cast<uint64_t *>(base + atInput)); }
    void near() const { __atomic_add_fetch(reinterpret_cast<uint32_t *>(base + atNear), 1, 5); }
    void put(uint32_t kind, uint32_t a, uint32_t b, uint32_t flags, float x, float y) const;
};

struct Line { QString time, kind, text; };
class Lines : public QAbstractListModel {                              // what an app says; kind: tool, app, error or dim
    Q_OBJECT
public:
    enum { Time = Qt::UserRole, Kind, Text }; QList<Line> all;
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : all.size(); }
    QVariant data(const QModelIndex &i, int role) const override { const Line &l = all[i.row()]; return role == Time ? l.time : role == Kind ? l.kind : l.text; }
    QHash<int, QByteArray> roleNames() const override { return {{Time, "time"}, {Kind, "kind"}, {Text, "text"}}; }
    void add(const QString &kind, const QString &text); void clear();
};

class Phone : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id MEMBER id CONSTANT)
    Q_PROPERTY(QString name MEMBER name NOTIFY changed)
    Q_PROPERTY(QString system MEMBER system NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed)                // off, starting, on, stopping
    Q_PROPERTY(bool on READ on NOTIFY changed)
    Q_PROPERTY(bool dark MEMBER dark NOTIFY changed)                   // its display is off
    Q_PROPERTY(bool folds READ folds NOTIFY changed)                   // it is one that folds
    Q_PROPERTY(int lies READ lies NOTIFY changed)                      // how far its picture has to be turned to the right: it is held sideways, or unfolded
    Q_PROPERTY(bool unfolded MEMBER unfolded NOTIFY changed)           // its inner screen is in use, whose picture lies on its side: top at the left
    Q_PROPERTY(int angle MEMBER angle NOTIFY changed)                  // how far it is open: 0 to 180
    Q_PROPERTY(QString doing MEMBER doing NOTIFY changed)              // what starting it is at, if it says so
    Q_PROPERTY(QVariantMap prefs MEMBER prefs NOTIFY prefsChanged)     // `ios set`: appearance, text-size...; empty: not known
    Q_PROPERTY(int recorded MEMBER recorded NOTIFY recordedChanged)    // seconds of the video that is being made; below 0: none is
    Q_PROPERTY(int wide MEMBER wide NOTIFY changed) Q_PROPERTY(int tall MEMBER tall NOTIFY changed)   // its screen, in pixels, upright
    Q_PROPERTY(int island MEMBER island NOTIFY changed)                // where its Dynamic Island ends, in pixels from the top; 0: it has none
    Q_PROPERTY(double corner MEMBER corner NOTIFY changed)             // the radius of its corners, as a part of the width
    Q_PROPERTY(double memory MEMBER memory NOTIFY changed)             // GB
    Q_PROPERTY(bool slim MEMBER slim NOTIFY changed)                 // services an app seldom needs do not start: ios slim
    Q_PROPERTY(QVariantList apps MEMBER apps NOTIFY appsChanged)
    Q_PROPERTY(QAbstractItemModel *lines READ shown CONSTANT)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(QString current MEMBER current NOTIFY followChanged)    // the app or project being worked on: its name
    Q_PROPERTY(QString source MEMBER source NOTIFY followChanged)      // and the file or folder it is run from, if one is known
    Q_PROPERTY(QString phase MEMBER phase NOTIFY followChanged)        // "", building, running, ended, crashed, failed
public:
    Phone(const QString &dir, const QString &id, QObject *parent); ~Phone();
    int wide = 1398, tall = 2034; double corner = 0.055; int island = 0; QString machine = "iPhone19,4"; QString dir, id, name, system, current, source, phase, doing; QVariantMap prefs; int angle = 0, turned = 0, recorded = -1; int lies() const { return (turned + (unfolded ? 90 : 0)) % 360; } Q_INVOKABLE void rotate(const QString &to = "next"); bool dark = false, unfolded = false, folding = false; double memory = 0; QVariantList apps; std::shared_ptr<Boot> boot;
    bool first = false; bool on() const { return !!boot; } bool folds() const { return machine == "iPhone19,4"; } QString state() const { return !busy.isEmpty() ? busy : on() ? "on" : first ? "starting" : "off"; } QAbstractItemModel *shown() { return &proxy; }
    QString filter() const { return find; } void setFilter(const QString &s) { find = s; proxy.setFilterFixedString(s); emit filterChanged(); }
    bool slim = false; Q_INVOKABLE void setSlim(bool on) { if (slim == on) return; slim = on; emit changed(); ios({"slim", on ? "on" : "off"}); }
    void look(bool apps_too);                                          // once a second: does it run, what is on it
    Q_INVOKABLE void start(); Q_INVOKABLE void stop(); Q_INVOKABLE void restart();
    Q_INVOKABLE void run(const QString &path);                         // a project folder, an .app or an .ipa: build, install, open, follow
    Q_INVOKABLE void open(const QString &bundle, const QString &title); Q_INVOKABLE void again(); Q_INVOKABLE void closeApp(const QString &bundle); Q_INVOKABLE void stopCurrent();
    Q_INVOKABLE void debug(const QString &what, bool attach); Q_INVOKABLE void removeApp(const QString &bundle); Q_INVOKABLE void showFiles(const QString &bundle); Q_INVOKABLE void showDisk();
    Q_INVOKABLE void press(int usage); Q_INVOKABLE void picture(); Q_INVOKABLE void fold(const QString &to = {}); Q_INVOKABLE void record(); Q_INVOKABLE void askPrefs(); Q_INVOKABLE void setPref(const QString &name, const QVariant &value); Q_INVOKABLE void copyLines();
    Q_INVOKABLE void rename(const QString &to);
    void ios(QStringList args, std::function<void(int, const QString &)> done = {}, std::function<void(const QString &)> line = {});
signals:
    void prefsChanged(); void recordedChanged(); void changed(); void appsChanged(); void followChanged(); void filterChanged(); void frame(); void problem(const QString &text); void note(const QString &text);
private:
    void follow(const QStringList &args); void take(const QString &line); void end(); void watch();
    QString busy, find, bundle; Lines lines; QSortFilterProxyModel proxy; QPointer<QProcess> child; std::function<void()> next, whenOn; QByteArray rest, seen; int left = 0, turn = 0; bool asking = false, reading = false; std::thread watcher, camera; std::atomic<bool> quit{false}, cut{false}; QTimer clock;
};

class Phones : public QObject {
    Q_OBJECT
    Q_PROPERTY(QList<Phone *> list MEMBER list NOTIFY listChanged)
    Q_PROPERTY(QString clean MEMBER clean NOTIFY setupChanged)          // the system a clean phone has; empty: there is no clean phone here
    Q_PROPERTY(bool working MEMBER working NOTIFY workingChanged)
    Q_PROPERTY(QString doing MEMBER doing NOTIFY workingChanged)       // what a longer job is at, as the command says it
    Q_PROPERTY(int copied MEMBER copied NOTIFY workingChanged)         // how far a new phone is, in percent; below 0: no telling
    Q_PROPERTY(QString left MEMBER left NOTIFY workingChanged)         // and how long that still takes, in words
    Q_PROPERTY(QString step MEMBER step NOTIFY setupChanged)            // what `ios setup` does now; empty: it does not run
    Q_PROPERTY(Phone *first MEMBER first NOTIFY setupChanged)          // the clean phone that `ios setup` starts for the first time; only to be looked at
    Q_PROPERTY(bool elsewhere MEMBER elsewhere NOTIFY setupChanged)    // it was started in a terminal, not here
    Q_PROPERTY(double part MEMBER part NOTIFY setupChanged)             // of a download, 0 to 1; below 0: no telling
public:
    Q_PROPERTY(QVariantList kinds MEMBER kinds NOTIFY setupChanged)    // what `ios setup` can make: model, pad, inches, folds, tested, ready, os (iOS or iPadOS), versions: {id, ios, tested, ready, space}
    Q_PROPERTY(QString wanted MEMBER wanted NOTIFY setupChanged)       // the model that is being got, or that is to be
    Q_PROPERTY(QString wantedIos MEMBER wantedIos NOTIFY setupChanged) // and its iOS
    Q_PROPERTY(QVariantList needs MEMBER needs NOTIFY needsChanged)    // what this computer lacks to run phones: name, note
    Q_PROPERTY(QString cure MEMBER cure NOTIFY needsChanged)           // the command that installs what can be installed
    Q_PROPERTY(QString checking MEMBER checking NOTIFY needsChanged)   // "": looked at; else what goes on
    Q_PROPERTY(QString folder READ folder NOTIFY folderChanged)          // where phones and iOS versions are
    Q_PROPERTY(bool movable READ movable NOTIFY folderChanged)         // nothing is there yet
    Q_PROPERTY(double room READ room NOTIFY folderChanged)             // GB free there
    Q_PROPERTY(bool shares READ shares NOTIFY folderChanged)           // copies there take no room of their own
    Q_PROPERTY(bool little READ little CONSTANT)                       // this computer has little memory: new devices are slim unless the user says otherwise
    Q_PROPERTY(bool portable READ portable NOTIFY folderChanged)       // this is an unpacked copy that is not in the app launcher
    explicit Phones(QObject *parent = nullptr); QList<Phone *> list; Phone *first = nullptr; QVariantList needs, kinds; QString wanted, wantedIos, cure, checking, clean, step;
    QString folder() const { return data(); } bool movable() const; double room() const; bool shares() const { return shares_at(data()); } bool portable() const; Q_INVOKABLE void check(); Q_INVOKABLE void mend(); Q_INVOKABLE void moveTo(const QString &to); Q_INVOKABLE void install();
    Q_INVOKABLE static void copy(const QString &text); Q_INVOKABLE static void show(const QString &path); double part = -1; int copied = -1; QString doing, left; bool working = false, elsewhere = false; void outside();
    Phone *find(const QString &id) const;
    Q_INVOKABLE void create(const QString &name, const QString &from, const QString &model = QString(), const QString &version = QString(), bool slim = false); bool little() const { return pc_memory() < 24; } Q_INVOKABLE void want(const QString &model, const QString &version = QString()); Q_INVOKABLE void remove(Phone *p); Q_INVOKABLE QString free(const QString &name) const;
    Q_INVOKABLE static QString fileOf(const QUrl &u) { return u.toLocalFile(); }
    Q_INVOKABLE void setup(const QString &file); Q_INVOKABLE void stopSetup();
    static QString root(), data(bool again = false);
signals:
    void needsChanged(); void folderChanged(); void note(const QString &text); void listChanged(); void setupChanged(); void setupDone(const QString &why); void workingChanged(); void made(const QString &id); void problem(const QString &text);
private:
    void look(); void lookFirst(); void ios(const QStringList &args, std::function<void(const QString &)> done); QTimer timer; int beat = 0; void newest(); QPointer<QProcess> getting; bool stopped = false; QStringList packages;
};
