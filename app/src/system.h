// What the app needs of the system it runs on: system_linux.cpp and system_windows.cpp do it.
#pragma once
#include <QProcess>
#include <QString>
#include <cstddef>
#include <cstdint>
struct Region { char *base = nullptr; size_t size = 0; void *more = nullptr; };   // the memory of a running boot, mapped wherever there is room
int region_owner(const QString &path);                                            // the first process of the boot with that region, 0 when it has ended
bool region_open(Region &r, const QString &path, int pid); void region_close(Region &r);
// As a futex: `there` is the word's address in the phone (Windows looks for sleepers by it), w is where it is here
void region_wake(const Region &r, uint32_t *w, uint64_t there); void region_wait(const Region &r, uint32_t *w, uint64_t there, uint32_t was, int ms);
double pc_memory();                                                                // GB of RAM in this computer
double boot_memory(int pid);                                                      // GB
void interrupt(QProcess *p);                                                      // Ctrl-C
void interrupt_all(QProcess *p);                                                  // and what it has started
void command_of(QProcess *p, const QString &root, const QStringList &args);       // how the command `ios` is started
bool processor_has(const char *what);                                             // avx2, f16c
bool setup_runs(int pid);                                                         // whether this is an `ios setup` that has not ended
bool link_folder(const QString &to, const QString &at), unlink_folder(const QString &at);     // AT stands for the folder TO
bool shares_at(const QString &dir);                                               // copies there take no room of their own
double room_at(const QString &dir);                                               // GB free where that folder is or will be
