// The app's needs of Linux.
#ifdef __linux__
#include "system.h"
#include <QFile>
#include <QFileInfo>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
static QByteArray contents(const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
int region_owner(const QString &path) { const int pid = path.mid(path.lastIndexOf('-') + 1).toInt(); return pid > 0 && contents(QString("/proc/%1/cmdline").arg(pid)).startsWith(QByteArray("build/iosrun\0/sbin/launchd", 26)) ? pid : 0; }
bool region_open(Region &r, const QString &path, int) {
    const int f = ::open(path.toUtf8().constData(), O_RDWR | O_CLOEXEC); struct stat s; if (f < 0) return false; void *p = MAP_FAILED; if (!fstat(f, &s) && s.st_size) p = mmap(nullptr, s.st_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, f, 0); ::close(f);
    if (p == MAP_FAILED) return false; r.base = (char *)p; r.size = s.st_size; return true; }
void region_close(Region &r) { if (r.base) munmap(r.base, r.size); r = {}; }
void region_wake(const Region &, uint32_t *w, uint64_t) { syscall(SYS_futex, w, FUTEX_WAKE, 0x7fffffff, nullptr, nullptr, 0); }
void region_wait(const Region &, uint32_t *w, uint64_t, uint32_t was, int ms) { const timespec t{ms / 1000, ms % 1000 * 1000000}; syscall(SYS_futex, w, FUTEX_WAIT, was, &t, nullptr, 0); }
double pc_memory() { return double(sysconf(_SC_PHYS_PAGES)) * sysconf(_SC_PAGESIZE) / (1 << 30); }
double boot_memory(int pid) {
    for (const QByteArray &l : contents(QString("/proc/%1/cgroup").arg(pid)).split('\n')) if (l.startsWith("0::")) { qint64 n = 0;
        for (const QByteArray &m : contents("/sys/fs/cgroup" + QString::fromUtf8(l.mid(3)) + "/memory.stat").split('\n')) if (m.startsWith("anon ") || m.startsWith("shmem ")) n += m.mid(m.indexOf(' ') + 1).toLongLong(); return n / 1073741824.0; } return 0; }
void interrupt(QProcess *p) { ::kill(p->processId(), SIGINT); }
void interrupt_all(QProcess *p) { ::kill(-p->processId(), SIGINT); }
bool processor_has(const char *what) { static const QByteArray cpu = contents("/proc/cpuinfo"); return cpu.contains(QByteArray(" ") + what); }
void command_of(QProcess *p, const QString &root, const QStringList &args) { p->setProgram(root + "/ios"); p->setArguments(args); }
bool setup_runs(int pid) { return pid > 0 && contents(QString("/proc/%1/cmdline").arg(pid)).split('\0').contains("setup"); }
bool link_folder(const QString &to, const QString &at) { return QFile::link(to, at); }
bool unlink_folder(const QString &at) { return QFile::remove(at); }
bool shares_at(const QString &dir) { struct statfs v; QString d = dir; while (statfs(QFile::encodeName(d).constData(), &v)) { const QString up = QFileInfo(d).path(); if (up == d) return false; d = up; } return v.f_type == 0x9123683E || v.f_type == 0x58465342; }   // btrfs, XFS
double room_at(const QString &dir) { struct statvfs v; QString d = dir; while (statvfs(QFile::encodeName(d).constData(), &v)) { const QString up = QFileInfo(d).path(); if (up == d) return 0; d = up; } return double(v.f_bavail) * v.f_frsize / 1e9; }
#endif
