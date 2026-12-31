// The key service (AppleKeyStore). The phone here has no passcode and no security chip: it is always unlocked. The answers about the
// lock are the real phone's (tools/keyprobe). Keys that the phone's chip wrapped cannot be opened; keys wrapped here only look wrapped:
// what is stored is no safer than any other file on this PC.
#include "guest.h"
#include "ipc.h"
#include "iokit.h"
#include <string.h>
#include <string>
static std::string hex(const char *h) { std::string s; for (; h[0] && h[1]; h += 2) { unsigned v; sscanf(h, "%2x", &v); s += (char)v; } return s; }
u32 keystore_call(Obj *c, Call &k) {
    (void)c; auto arg = [&](u32 i) { return i < k.in.size() ? k.in[i] : 0; }; const i64 bag = (i64)arg(0); const bool user = bag == 0 || bag == -3 || bag == -501, system = bag == -6;
    auto data = [&](const char *h) -> u32 { std::string s = hex(h); if (k.cap < s.size()) return kNoSpace; k.sout = s; return 0; }; static const char tag[] = "iosrun:1";
    switch (k.sel) {
    case 0: return 0;                                             // hello
    case 7: if (k.out.empty()) return kBadArg; if (!user && !system) return kNotFound; k.out = {user ? 0x6400006ull : 4ull}; return 0;                     // the lock state
    case 0x11: case 0x23: if (!user && !system) return kNotFound;                                                                                       // the same with its details, in two orders
        if (k.sel == 0x11) return data(user ? "317730080c0262680202fe0b30080c036d756102010a30070c02736202010030080c0373666102010030080c0373677302010030080c03736c7302010330080c03736d7302010030090c0473726364020100300a0c02737302040640000630190c0575757569640410c132c21903e649fdb4f3da047ef549ff" : "317330070c0262680201fa30080c036d756102010a30070c02736202010030080c0373666102010030080c0373677302010030080c03736c7302010030080c03736d7302010030090c047372636402010030070c02737302010430190c057575756964041000000000000000000000000000000000");
        return data(user ? "317730080c0373677302010030190c0575757569640410c132c21903e649fdb4f3da047ef549ff30080c0373666102010030080c0262680202fe0b30070c02736202010030090c047372636402010030080c03736c7302010330080c03736d73020100300a0c02737302040640000630080c036d756102010a" : "317330080c0373677302010030190c05757575696404100000000000000000000000000000000030080c0373666102010030070c0262680201fa30070c02736202010030090c047372636402010030080c03736c7302010030080c03736d7302010030070c02737302010430080c036d756102010a");
    case 0x1f: return bag ? (u32)kNotFound : data("31819030070c026366020106300a0c03657470020302a30030080c036d6265010100300a0c036570700203093a8030190c056775756964041066355b8dbd63441fa13f4030beda182930080c036d756102010a30080c0363706702010030070c02626402010530190c0575757569640410c132c21903e649fdb4f3da047ef549ff30070c02677002010030070c026d73010100");   // its settings
    case 0xe: return kNotFound; case 0x5: case 0x6b: case 0x8e: return 0xe00002c1;                                                                       // not for ordinary programs
    case 0xa: { if (k.sin.empty() || k.sin.size() + 8 > k.cap) return kBadArg; k.sout = std::string(tag, 8) + k.sin; for (size_t i = 8; i < k.sout.size(); i++) k.sout[i] ^= 0x5a; if (!k.out.empty()) k.out = {arg(1)}; return 0; }       // wrap a key
    case 0xb: { if (k.sin.size() <= 8 || memcmp(k.sin.data(), tag, 8)) return kError; if (k.cap < k.sin.size() - 8) return kNoSpace; k.sout = k.sin.substr(8); for (char &b : k.sout) b ^= 0x5a; return 0; }                                // unwrap one
    }
    logf("iosrun: %s: key service call %#x not handled (%zu numbers %#lx %#lx %#lx, %zu bytes, wants %zu, %lu bytes)", g_space->name, k.sel, k.in.size(), arg(0), arg(1), arg(2), k.sin.size(), k.out.size(), k.cap);
    return kUnsupported; }
