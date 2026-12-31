// The app's needs of Windows. A phone is a tree of processes; the first one's number ends the name of its shared region, and its variables say where the list of sleepers is (src/os_windows.cpp).
#ifdef _WIN32
#include "system.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStorageInfo>
#include "../../src/windows/outside.h"
#include <psapi.h>
using namespace outside;
struct More { HANDLE root = nullptr; Table *t = nullptr; ~More() { if (t) UnmapViewOfFile(t); if (root) CloseHandle(root); } };
static bool is_engine(HANDLE p) { wchar_t b[4096]; DWORD n = 4096; return QueryFullProcessImageNameW(p, 0, b, &n) && n > 10 && !_wcsicmp(b + n - 10, L"iosrun.exe") && WaitForSingleObject(p, 0) == WAIT_TIMEOUT; }
int region_owner(const QString &path) { const int pid = path.mid(path.lastIndexOf('-') + 1).toInt(); if (pid <= 0) return 0; const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid); if (!p) return 0; const bool ok = is_engine(p); CloseHandle(p); return ok ? pid : 0; }
bool region_open(Region &r, const QString &path, int pid) {
    QString n = path; n.replace('/', '-'); const HANDLE h = OpenFileMappingW(FILE_MAP_WRITE | FILE_MAP_READ, FALSE, (const wchar_t *)("Local\\iosrun" + n).utf16()); if (!h) return false;
    r.base = (char *)MapViewOfFile(h, FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, 0); CloseHandle(h); if (!r.base) return false; MEMORY_BASIC_INFORMATION m; r.size = 0; for (char *p = r.base; VirtualQuery(p, &m, sizeof m) && m.AllocationBase == r.base; p += m.RegionSize) r.size += m.RegionSize;
    auto *x = new More; r.more = x; x->root = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid); if (x->root) x->t = sleepers(x->root); return true; }
void region_close(Region &r) { if (r.base) UnmapViewOfFile(r.base); delete (More *)r.more; r = {}; }
void region_wake(const Region &r, u32 *, u64 there) { auto *x = (More *)r.more; if (x && x->t) wake(x->root, x->t, there); }
// Nobody could tidy up after an app that ends while it sleeps in the phone's list. So it only looks: every two milliseconds while pictures come, else every ten.
void region_wait(const Region &, u32 *w, u64, u32 was, int ms) {
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS); thread_local u64 last = 0; const u64 t0 = GetTickCount64();
    for (;;) { const u64 t = GetTickCount64(); if (__atomic_load_n(w, __ATOMIC_ACQUIRE) != was) { last = t; return; } if (t - t0 >= (u64)ms) return; LARGE_INTEGER d; d.QuadPart = t - last < 1000 ? -20000 : -100000; SetWaitableTimer(timer, &d, 0, nullptr, nullptr, FALSE); WaitForSingleObject(timer, 100); } }
struct Counters { PROCESS_MEMORY_COUNTERS_EX c; SIZE_T own; ULONG64 shared; };         // PROCESS_MEMORY_COUNTERS_EX2, which our headers do not have
double pc_memory() { MEMORYSTATUSEX m{sizeof m}; return GlobalMemoryStatusEx(&m) ? double(m.ullTotalPhys) / (1 << 30) : 64; }
double boot_memory(int pid) {                                          // what is in RAM, the shared region once. The phone's programs are those in its job (spawn.cpp)
    const HANDLE job = OpenJobObjectW(JOB_OBJECT_QUERY, FALSE, (L"iosrun-job-" + std::to_wstring(pid)).c_str()); if (!job) return 0;
    std::vector<ULONG_PTR> b(2050); auto *l = (JOBOBJECT_BASIC_PROCESS_ID_LIST *)b.data(); const bool ok = QueryInformationJobObject(job, JobObjectBasicProcessIdList, l, DWORD(b.size() * sizeof b[0]), nullptr); CloseHandle(job); if (!ok) return 0;   // closed at once: the phone ends with the last handle
    double all = 0; ULONG64 shared = 0; for (DWORD i = 0; i < l->NumberOfProcessIdsInList; i++) if (const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)l->ProcessIdList[i])) { Counters c{}; if (GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&c, sizeof c)) { all += c.own; shared = std::max(shared, c.shared); } CloseHandle(p); } return (all + shared) / 1073741824.0; }
void interrupt(QProcess *p) { AttachConsole((DWORD)p->processId()); SetConsoleCtrlHandler(nullptr, TRUE); GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0); Sleep(50); FreeConsole(); SetConsoleCtrlHandler(nullptr, FALSE); }
void interrupt_all(QProcess *p) { interrupt(p); }                      // all of them have that console
bool processor_has(const char *what) { return IsProcessorFeaturePresent(!strcmp(what, "avx2") ? PF_AVX2_INSTRUCTIONS_AVAILABLE : PF_AVX_INSTRUCTIONS_AVAILABLE); }   // Windows does not tell of f16c, which every processor with AVX2 has
void command_of(QProcess *p, const QString &root, const QStringList &args) { SetConsoleCtrlHandler(nullptr, FALSE);      // it is stopped by Ctrl-C, which a program ignores whose parent does
    const QString own = root + "/python/python.exe"; p->setProgram(QFileInfo::exists(own) ? own : QStandardPaths::findExecutable("python")); p->setArguments(QStringList{root + "/ios"} + args); }
bool setup_runs(int pid) { const HANDLE p = pid > 0 ? OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid) : nullptr; if (!p) return false; const bool on = WaitForSingleObject(p, 0) == WAIT_TIMEOUT; CloseHandle(p); return on; }
bool link_folder(const QString &to, const QString &at) {               // a junction, which needs no rights as a symbolic link does
    QProcess p; p.setProgram("cmd.exe"); p.setNativeArguments("/d /c mklink /J \"" + QDir::toNativeSeparators(at) + "\" \"" + QDir::toNativeSeparators(to) + "\""); p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_NO_WINDOW; }); p.start(); return p.waitForFinished(9000) && !p.exitCode(); }
bool unlink_folder(const QString &at) { return RemoveDirectoryW((const wchar_t *)QDir::toNativeSeparators(at).utf16()); }     // of a junction only itself
bool shares_at(const QString &) { return false; }
double room_at(const QString &dir) { QString d = dir; while (!QFileInfo::exists(d) && QFileInfo(d).path() != d) d = QFileInfo(d).path(); return QStorageInfo(d).bytesAvailable() / 1e9; }
#endif
