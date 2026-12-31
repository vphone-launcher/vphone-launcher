// Instructions the translator lacks: 16-bit floats (FEAT_FP16, FHM, half FCMA), SQRDMLAH and the 8-bit matrix products. One at a time, by the
// book; checked against qemu-aarch64 by tools/half. R gives x(n), setx(n, v), v(n), setv(n, v), nzcv(), setnzcv(v).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
namespace half {
typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;
struct Vec { union { u16 h[8]; u32 s[4]; u64 d[2]; uint8_t b[16]; }; };
inline float wide(u16 h) { _Float16 f; memcpy(&f, &h, 2); return f; }
template <class T> u16 pack(T v) { _Float16 f = (_Float16)v; u16 h; memcpy(&h, &f, 2); return h; }
inline bool nan(u16 h) { return (h & 0x7fff) > 0x7c00; }
inline bool snan(u16 h) { return nan(h) && !(h & 0x200); }
inline bool inf(u16 h) { return (h & 0x7fff) == 0x7c00; }
inline bool zero(u16 h) { return !(h & 0x7fff); }
constexpr u16 kNan = 0x7e00;
inline u16 pick(u16 a, u16 b) { return snan(a) ? a | 0x200 : snan(b) ? b | 0x200 : nan(a) ? a : b; }        // which of two operands' NaN is the answer
template <class T> u16 done(T v) { return v != v ? kNan : pack(v); }
inline u16 add(u16 a, u16 b) { return nan(a) || nan(b) ? pick(a, b) : done(wide(a) + wide(b)); }
inline u16 sub(u16 a, u16 b) { return nan(a) || nan(b) ? pick(a, b) : done(wide(a) - wide(b)); }
inline u16 mul(u16 a, u16 b) { return nan(a) || nan(b) ? pick(a, b) : done(wide(a) * wide(b)); }
inline u16 mulx(u16 a, u16 b) { return nan(a) || nan(b) ? pick(a, b) : (inf(a) && zero(b)) || (zero(a) && inf(b)) ? (a ^ b) & 0x8000 | 0x4000 : mul(a, b); }
inline u16 div(u16 a, u16 b) { return nan(a) || nan(b) ? pick(a, b) : done((double)wide(a) / wide(b)); }
inline u16 max(u16 a, u16 b) { if (nan(a) || nan(b)) return pick(a, b); if (zero(a) && zero(b)) return a & b; return wide(a) > wide(b) ? a : b; }
inline u16 min(u16 a, u16 b) { if (nan(a) || nan(b)) return pick(a, b); if (zero(a) && zero(b)) return a | b; return wide(a) < wide(b) ? a : b; }
inline u16 nm(u16 (*f)(u16, u16), u16 a, u16 b) { const bool qa = nan(a) && !snan(a), qb = nan(b) && !snan(b); return qa && !nan(b) ? b : qb && !nan(a) ? a : f(a, b); }
inline u16 fma(u16 c, u16 a, u16 b) {                                    // c + a * b, rounded once
    const bool bad = (inf(a) && zero(b)) || (zero(a) && inf(b));
    if (nan(c) || nan(a) || nan(b)) { if (snan(c)) return c | 0x200; if (snan(a)) return a | 0x200; if (snan(b)) return b | 0x200; if (nan(c)) return bad ? kNan : c; return nan(a) ? a : b; }
    return done((long double)wide(c) + (long double)wide(a) * (long double)wide(b));
}
inline u32 fmas(u32 c, u16 a, u16 b) {                                    // the same into a 32-bit float
    float f, r; memcpy(&f, &c, 4); const float x = wide(a), y = wide(b); u32 o; const bool cn = f != f, cs = cn && !(c & 0x400000), bad = (inf(a) && zero(b)) || (zero(a) && inf(b));
    auto up = [](u16 h) { return (u32)(h & 0x8000) << 16 | 0x7fc00000 | (u32)(h & 0x3ff) << 13; };
    if (cn || nan(a) || nan(b)) { if (cs) return c | 0x400000; if (snan(a)) return up(a); if (snan(b)) return up(b); if (cn) return bad ? 0x7fc00000 : c; return nan(a) ? up(a) : up(b); }
    r = (float)((long double)f + (long double)x * (long double)y); if (std::isfinite(f) && f != 0 && x * y != 0) r = std::fma(x, y, f); if (r != r) return 0x7fc00000; memcpy(&o, &r, 4); return o;
}
inline u16 neg(u16 a) { return a ^ 0x8000; }
inline u16 sqrt(u16 a) { return nan(a) ? a | 0x200 : done(std::sqrt((double)wide(a))); }
inline u16 recps(u16 a, u16 b) { a = neg(a); if (nan(a) || nan(b)) return pick(a, b); if ((inf(a) && zero(b)) || (zero(a) && inf(b))) return 0x4000; return done(2.0L + (long double)wide(a) * (long double)wide(b)); }
inline u16 rsqrts(u16 a, u16 b) { a = neg(a); if (nan(a) || nan(b)) return pick(a, b); if ((inf(a) && zero(b)) || (zero(a) && inf(b))) return 0x3e00; return done((3.0L + (long double)wide(a) * (long double)wide(b)) / 2); }
inline u16 recpe(u16 a) {
    if (nan(a)) return a | 0x200; const u16 s = a & 0x8000; if (inf(a)) return s; if (zero(a)) return s | 0x7c00; if ((a & 0x7fff) < 0x100) return s | 0x7c00;      // too small: infinity
    int e = a >> 10 & 31; u32 f = a & 0x3ff; if (!e) { if (f & 0x200) f = f << 1 & 0x3ff; else { e = -1; f = f << 2 & 0x3ff; } }
    u32 q = 256 | f >> 2; q = q * 2 + 1; u32 r = ((1u << 19) / q + 1) / 2 & 255; int o = 29 - e; u32 m = r << 2; if (o == 0) m = 0x200 | m >> 1; else if (o == -1) { m = 0x100 | m >> 2; o = 0; } return s | o << 10 | m;
}
inline u16 rsqrte(u16 a) {
    if (nan(a)) return a | 0x200; if (zero(a)) return (a & 0x8000) | 0x7c00; if (a & 0x8000) return kNan; if (inf(a)) return 0;
    int e = a >> 10 & 31; u32 f = a & 0x3ff; if (!e) { while (!(f & 0x200)) { f <<= 1; e--; } f = f << 1 & 0x3ff; }
    u32 q = e & 1 ? 128 | f >> 3 : 256 | f >> 2; q = q < 256 ? q * 2 + 1 : ((q >> 1 << 1) + 1) * 2; u32 b = 512; while ((u64)q * (b + 1) * (b + 1) < 1u << 28) b++; const u32 r = (b + 1) / 2 & 255; return ((44 - e) / 2) << 10 | r << 2;
}
inline u16 recpx(u16 a) { return nan(a) ? a | 0x200 : (a & 0x8000) | ((a & 0x7c00) ? (~a & 0x7c00) : 0x7800); }
enum { N, P, M, Z, A, X };                                               // to nearest even, up, down, to zero, to nearest away, as FPCR says (nearest)
inline double turn(double v, int mode) { return mode == P ? std::ceil(v) : mode == M ? std::floor(v) : mode == Z ? std::trunc(v) : mode == A ? std::round(v) : std::nearbyint(v); }
inline u16 rint(u16 a, int mode) { if (nan(a)) return a | 0x200; if (inf(a) || zero(a)) return a; const double r = turn(wide(a), mode); return r == 0 ? a & 0x8000 : pack(r); }
inline u64 toint(u16 a, int mode, int bits, bool sign, int fbits = 0) {   // saturating
    if (nan(a)) return 0; const u64 top = sign ? (1ull << (bits - 1)) - 1 : bits == 64 ? ~0ull : (1ull << bits) - 1; const u64 all = bits == 64 ? ~0ull : (1ull << bits) - 1, low = sign ? (~top) & all : 0;
    if (inf(a)) return a & 0x8000 ? low : top; const long double r = fbits || mode != N ? (long double)turn(std::ldexp((double)wide(a), fbits), mode) : (long double)turn(wide(a), mode);
    if (r < 0) return !sign || -r > (long double)top + 1 ? low : (u64)(i64)r & all; return r > (long double)top ? top : (u64)r;
}
inline u16 fromint(u64 v, int bits, bool sign, int fbits = 0) {
    bool n = false; if (bits < 64) v &= (1ull << bits) - 1; if (sign && v >> (bits - 1) & 1) { n = true; v = (bits < 64 ? (1ull << bits) : 0) - v; } return pack(std::ldexp(n ? -(long double)v : (long double)v, -fbits));   // 64 bits fit a long double exactly
}
inline u16 imm(u32 b) { return (b & 128) << 8 | (b & 64 ? 0x3000 : 0x4000) | (b & 63) << 6; }
inline u32 cmp(u16 a, u16 b) { if (nan(a) || nan(b)) return 3; const float x = wide(a), y = wide(b); return x == y ? 6 : x < y ? 8 : 2; }
inline bool holds(u32 c, u32 f) { const bool n = f >> 3 & 1, z = f >> 2 & 1, y = f >> 1 & 1, v = f & 1; bool r = false; switch (c >> 1) { case 0: r = z; break; case 1: r = y; break; case 2: r = n; break; case 3: r = v; break; case 4: r = y && !z; break; case 5: r = n == v; break; case 6: r = n == v && !z; break; case 7: return true; } return c & 1 ? !r : r; }
inline u32 three(int key, u16 d, u16 a, u16 b, bool &ok) {                // key: U, a, opcode; one lane
    auto c = [](bool t) { return t ? 0xffffu : 0u; }; const float x = wide(a), y = wide(b);
    switch (key) { case 0x00: return nm(max, a, b); case 0x01: return fma(d, a, b); case 0x02: return add(a, b); case 0x03: return mulx(a, b); case 0x04: return c(x == y); case 0x06: return max(a, b); case 0x07: return recps(a, b);
    case 0x08: return nm(min, a, b); case 0x09: return fma(d, neg(a), b); case 0x0a: return sub(a, b); case 0x0e: return min(a, b); case 0x0f: return rsqrts(a, b);
    case 0x13: return mul(a, b); case 0x14: return c(x >= y); case 0x15: return c(std::fabs(x) >= std::fabs(y)); case 0x17: return div(a, b); case 0x1a: { const u16 r = sub(a, b); return r & 0x7fff; } case 0x1c: return c(x > y); case 0x1d: return c(std::fabs(x) > std::fabs(y)); }
    ok = false; return 0;
}
inline u32 two(int key, u16 a, bool scalar, bool &ok) {                   // key: U, a, opcode
    auto c = [](bool t) { return t ? 0xffffu : 0u; }; const float x = wide(a); auto to = [&](int m, bool s) { return (u32)toint(a, m, 16, s); }; const bool vector = !scalar;
    switch (key) { case 0x1a: return to(N, true); case 0x1b: return to(M, true); case 0x1c: return to(A, true); case 0x1d: return fromint(a, 16, true); case 0x2c: return c(x > 0); case 0x2d: return c(x == 0); case 0x2e: return c(x < 0); case 0x3a: return to(P, true); case 0x3b: return to(Z, true); case 0x3d: return recpe(a);
    case 0x5a: return to(N, false); case 0x5b: return to(M, false); case 0x5c: return to(A, false); case 0x5d: return fromint(a, 16, false); case 0x6c: return c(x >= 0); case 0x6d: return c(x <= 0); case 0x7a: return to(P, false); case 0x7b: return to(Z, false); case 0x7d: return rsqrte(a);
    case 0x3f: if (scalar) return recpx(a); break; }
    if (vector) switch (key) { case 0x18: return rint(a, N); case 0x19: return rint(a, M); case 0x2f: return a & 0x7fff; case 0x38: return rint(a, P); case 0x39: return rint(a, Z); case 0x58: return rint(a, A); case 0x59: return rint(a, X); case 0x6f: return neg(a); case 0x79: return rint(a, X); case 0x7f: return sqrt(a); }
    ok = false; return 0;
}
inline i64 clip(i64 v, int bits) { const i64 t = (1ll << (bits - 1)) - 1; return v > t ? t : v < -t - 1 ? -t - 1 : v; }
template <class R> bool step(u32 i, R &r) {
    const u32 rd = i & 31, rn = i >> 5 & 31, rm = i >> 16 & 31, U = i >> 29 & 1, Q = i >> 30 & 1, a = i >> 23 & 1; bool ok = true;
    auto lane = [&](u32 n) { return r.v(n).h[0]; }; auto one = [&](u16 h) { Vec o{}; o.h[0] = h; r.setv(rd, o); return true; }; auto x = [&](u32 n) { return n == 31 ? 0 : r.x(n); }; auto setx = [&](u64 v, bool sf) { if (rd != 31) r.setx(rd, sf ? v : (u32)v); return true; };
    const bool sf = i >> 31;
    if ((i & 0x7fe0fc00) == 0x1ee00000) {                                // to and from whole numbers
        const u32 mode = i >> 19 & 3, op = i >> 16 & 7; const int bits = sf ? 64 : 32;
        if (op < 2) return setx(toint(lane(rn), mode == 0 ? N : mode == 1 ? P : mode == 2 ? M : Z, bits, !op), sf); if (mode) return false;
        if (op < 4) return one(fromint(x(rn), bits, op == 2)); if (op < 6) return setx(toint(lane(rn), A, bits, op == 4), sf); if (op == 6) return setx(lane(rn), sf); return one(x(rn));
    }
    if ((i & 0x7fe00000) == 0x1ec00000) { const u32 mode = i >> 19 & 3, op = i >> 16 & 7; const int f = 64 - (i >> 10 & 63), bits = sf ? 64 : 32; if (f > bits) return false; if (mode == 0 && (op == 2 || op == 3)) return one(fromint(x(rn), bits, op == 2, f)); if (mode == 3 && op < 2) return setx(toint(lane(rn), Z, bits, !op, f), sf); return false; }
    if ((i & 0xffe07c00) == 0x1ee04000) { const u16 h = lane(rn); switch (i >> 15 & 63) { case 0: return one(h); case 1: return one(h & 0x7fff); case 2: return one(neg(h)); case 3: return one(sqrt(h)); case 8: return one(rint(h, N)); case 9: return one(rint(h, P)); case 10: return one(rint(h, M)); case 11: return one(rint(h, Z)); case 12: return one(rint(h, A)); case 14: case 15: return one(rint(h, X));
        case 4: { Vec o{}; float f = wide(h); if (nan(h)) o.s[0] = (u32)(h & 0x8000) << 16 | 0x7fc00000 | (u32)(h & 0x3ff) << 13; else memcpy(o.s, &f, 4); r.setv(rd, o); return true; } case 5: { Vec o{}; double f = wide(h); if (nan(h)) o.d[0] = (u64)(h & 0x8000) << 48 | 0x7ff8000000000000 | (u64)(h & 0x3ff) << 42; else memcpy(o.d, &f, 8); r.setv(rd, o); return true; } } return false; }
    if ((i & 0xffe00c00) == 0x1ee00800) { const u16 p = lane(rn), q = lane(rm); switch (i >> 12 & 15) { case 0: return one(mul(p, q)); case 1: return one(div(p, q)); case 2: return one(add(p, q)); case 3: return one(sub(p, q)); case 4: return one(max(p, q)); case 5: return one(min(p, q)); case 6: return one(nm(max, p, q)); case 7: return one(nm(min, p, q)); case 8: return one(neg(mul(p, q))); } return false; }
    if ((i & 0xffc00000) == 0x1fc00000) { const u32 o1 = i >> 21 & 1, o0 = i >> 15 & 1; const u16 c = lane(i >> 10 & 31), p = lane(rn), q = lane(rm); return one(fma(o1 ? neg(c) : c, o1 != o0 ? neg(p) : p, q)); }
    if ((i & 0xffe0fc07) == 0x1ee02000) { r.setnzcv(cmp(lane(rn), i & 8 ? 0 : lane(rm))); return true; }
    if ((i & 0xffe00c00) == 0x1ee00400) { r.setnzcv(holds(i >> 12 & 15, r.nzcv()) ? cmp(lane(rn), lane(rm)) : i & 15); return true; }
    if ((i & 0xffe00c00) == 0x1ee00c00) return one(holds(i >> 12 & 15, r.nzcv()) ? lane(rn) : lane(rm));
    if ((i & 0xffe01fe0) == 0x1ee01000) return one(imm(i >> 13 & 255));
    const bool vec = (i & 0x9e000000) == 0x0e000000, sca = (i & 0xde000000) == 0x5e000000; if (!vec && !sca) return false; const int n = sca ? 1 : Q ? 8 : 4; Vec o{};
    auto fin = [&] { if (ok) r.setv(rd, o); return ok; };
    if (!(i & 0x01000000)) {
        if ((i & 0x00600000) == 0x00400000 && (i & 0xc400) == 0x0400) {       // three the same
            const Vec p = r.v(rn), q = r.v(rm), d = r.v(rd); const int op = i >> 11 & 7, key = U << 4 | a << 3 | op; 
            if (sca && !(key == 3 || key == 4 || key == 7 || key == 0xf || key == 0x14 || key == 0x15 || key == 0x1a || key == 0x1c || key == 0x1d)) return false;
            if (key == 0x10 || key == 0x12 || key == 0x16 || key == 0x18 || key == 0x1e) { u16 all[16]; memcpy(all, p.h, n * 2); memcpy(all + n, q.h, n * 2); for (int l = 0; l < n; l++) { const u16 s = all[2 * l], t = all[2 * l + 1]; o.h[l] = key == 0x10 ? nm(max, s, t) : key == 0x12 ? add(s, t) : key == 0x16 ? max(s, t) : key == 0x18 ? nm(min, s, t) : min(s, t); } return fin(); }
            for (int l = 0; l < n && ok; l++) o.h[l] = three(key, d.h[l], p.h[l], q.h[l], ok); return fin();
        }
        if ((i & 0x007e0c00) == 0x00780800) { const Vec p = r.v(rn); const int key = U << 6 | a << 5 | (i >> 12 & 31); for (int l = 0; l < n && ok; l++) o.h[l] = two(key, p.h[l], sca, ok); return fin(); }
        if ((i & 0x007e0c00) == 0x00300800 && !U) {                         // across the lanes; a pair
            const Vec p = r.v(rn); const int op = i >> 12 & 31; if (sca) { if (op == 0xd && !a) return one(add(p.h[0], p.h[1])); if (op != 0xc && op != 0xf) return false; auto f = a ? min : max; return one(op == 0xc ? nm(f, p.h[0], p.h[1]) : f(p.h[0], p.h[1])); }
            if (op != 0xc && op != 0xf) return false; auto f = a ? min : max; Vec w = p; for (int k = n; k > 1; k /= 2) for (int l = 0; l < k / 2; l++) w.h[l] = op == 0xc ? nm(f, w.h[2 * l], w.h[2 * l + 1]) : f(w.h[2 * l], w.h[2 * l + 1]); return one(w.h[0]);
        }
        if (U && !(i & 0x00200000) && ((i & 0xfc00) == 0x8400 || (i & 0xfc00) == 0x8c00)) {   // SQRDML{A,S}H
            const u32 z = i >> 22 & 3; if (z != 1 && z != 2) return false; const Vec p = r.v(rn), q = r.v(rm), d = r.v(rd); const bool minus = i & 0x800; const int c = sca ? 1 : (Q ? 16 : 8) >> z;
            for (int l = 0; l < c; l++) if (z == 1) { const i64 t = 2ll * (i16)p.h[l] * (i16)q.h[l]; o.h[l] = clip((((i64)(i16)d.h[l] << 16) + (minus ? -t : t) + (1 << 15)) >> 16, 16); } else { const __int128 t = (__int128)2 * (i32)p.s[l] * (i32)q.s[l], w = (((__int128)(i32)d.s[l] << 32) + (minus ? -t : t) + (1ll << 31)) >> 32; o.s[l] = clip(w > INT64_MAX ? INT64_MAX : (i64)w, 32); } return fin();
        }
        if (vec && (i & 0x00e00000) == 0x00400000 && U && ((i & 0xec00) == 0xe400 || (i & 0xe400) == 0xc400)) {   // FCADD, FCMLA
            const Vec p = r.v(rn), q = r.v(rm), d = r.v(rd); if ((i & 0xe000) == 0xe000) { const bool r270 = i & 0x1000; for (int l = 0; l < n; l += 2) { o.h[l] = add(p.h[l], r270 ? q.h[l + 1] : neg(q.h[l + 1])); o.h[l + 1] = add(p.h[l + 1], r270 ? neg(q.h[l]) : q.h[l]); } return fin(); }
            const int rot = i >> 11 & 3; for (int l = 0; l < n; l += 2) { const u16 e = rot & 1 ? p.h[l + 1] : p.h[l]; u16 s = rot & 1 ? q.h[l + 1] : q.h[l], t = rot & 1 ? q.h[l] : q.h[l + 1]; if (rot == 1 || rot == 2) s = neg(s); if (rot >= 2) t = neg(t); o.h[l] = fma(d.h[l], e, s); o.h[l + 1] = fma(d.h[l + 1], e, t); } return fin();
        }
        if (vec && ((!U && (i & 0x0060fc00) == 0x0020ec00) || (U && (i & 0x0060fc00) == 0x0020cc00))) { const Vec p = r.v(rn), q = r.v(rm), d = r.v(rd); const int c = Q ? 4 : 2, b = U ? c : 0; for (int l = 0; l < c; l++) o.s[l] = fmas(d.s[l], a ? neg(p.h[b + l]) : p.h[b + l], q.h[b + l]); return fin(); }   // FML{A,S}L
        if (vec && (i & 0x00e00000) == 0x00800000) {                        // 8-bit products
            const Vec p = r.v(rn), q = r.v(rm); o = r.v(rd); const u32 op = i >> 10 & 63; auto s8 = [](uint8_t v) { return (int)(int8_t)v; };
            if (op == 0x27 && !U) { for (int l = 0; l < (Q ? 4 : 2); l++) for (int k = 0; k < 4; k++) o.s[l] += p.b[4 * l + k] * s8(q.b[4 * l + k]); if (!Q) o.d[1] = 0; return fin(); }
            if ((op == 0x29 || (op == 0x2b && !U)) && Q) { for (int y = 0; y < 2; y++) for (int z = 0; z < 2; z++) for (int k = 0; k < 8; k++) { const uint8_t e = p.b[8 * y + k], f = q.b[8 * z + k]; o.s[2 * y + z] += op == 0x2b ? e * s8(f) : U ? e * f : s8(e) * s8(f); } return fin(); }
        }
        return false;
    }
    const u32 L = i >> 21 & 1, Mb = i >> 20 & 1, H = i >> 11 & 1, op = i >> 12 & 15, z = i >> 22 & 3;                       // by element
    if (!(i & 0x400)) {
        const Vec p = r.v(rn), d = r.v(rd); const u16 e = r.v(rm & 15).h[H << 2 | L << 1 | Mb];
        if (z == 0 && ((!U && (op == 1 || op == 5 || op == 9)) || (U && op == 9))) { for (int l = 0; l < n; l++) o.h[l] = op == 1 ? fma(d.h[l], p.h[l], e) : op == 5 ? fma(d.h[l], neg(p.h[l]), e) : U ? mulx(p.h[l], e) : mul(p.h[l], e); return fin(); }
        if (vec && z == 2 && (U ? op == 8 || op == 12 : op == 0 || op == 4)) { const int c = Q ? 4 : 2, b = U ? c : 0; for (int l = 0; l < c; l++) o.s[l] = fmas(d.s[l], op & 4 ? neg(p.h[b + l]) : p.h[b + l], e); return fin(); }
        if (vec && U && z == 1 && (op & 9) == 1) { if (H && !Q) return false; const Vec q = r.v(rm); const int k = (H << 1 | L) * 2, rot = op >> 1 & 3; for (int l = 0; l < n; l += 2) { const u16 f = rot & 1 ? p.h[l + 1] : p.h[l]; u16 s = rot & 1 ? q.h[k + 1] : q.h[k], t = rot & 1 ? q.h[k] : q.h[k + 1]; if (rot == 1 || rot == 2) s = neg(s); if (rot >= 2) t = neg(t); o.h[l] = fma(d.h[l], f, s); o.h[l + 1] = fma(d.h[l + 1], f, t); } return fin(); }
        if (U && (op == 13 || op == 15) && (z == 1 || z == 2)) { const bool minus = op == 15; const int c = sca ? 1 : (Q ? 16 : 8) >> z; const u32 f = r.v(rm).s[H << 1 | L];
            for (int l = 0; l < c; l++) if (z == 1) { const i64 t = 2ll * (i16)p.h[l] * (i16)e; o.h[l] = clip((((i64)(i16)d.h[l] << 16) + (minus ? -t : t) + (1 << 15)) >> 16, 16); } else { const __int128 t = (__int128)2 * (i32)p.s[l] * (i32)f, w = (((__int128)(i32)d.s[l] << 32) + (minus ? -t : t) + (1ll << 31)) >> 32; o.s[l] = clip(w > INT64_MAX ? INT64_MAX : (i64)w, 32); } return fin(); }
        if (vec && !U && op == 15 && (z == 0 || z == 2)) { const u32 f = r.v(rm).s[H << 1 | L]; o = d; for (int l = 0; l < (Q ? 4 : 2); l++) for (int k = 0; k < 4; k++) { const uint8_t y = p.b[4 * l + k], w = f >> 8 * k; o.s[l] += z == 2 ? y * (int)(int8_t)w : (int)(int8_t)y * w; } if (!Q) o.d[1] = 0; return fin(); }
        return false;
    }
    if (vec && !U && (i & 0x00f8fc00) == 0xfc00) { const u16 v = imm((i >> 16 & 7) << 5 | rn); for (int l = 0; l < n; l++) o.h[l] = v; return fin(); }
    if ((i & 0x00f00000) == 0x00100000 && ((i & 0xfc00) == 0xe400 || (i & 0xfc00) == 0xfc00)) { const int f = 32 - (i >> 16 & 31); const Vec p = r.v(rn); for (int l = 0; l < n; l++) o.h[l] = (i & 0xfc00) == 0xe400 ? fromint(p.h[l], 16, !U, f) : (u16)toint(p.h[l], Z, 16, !U, f); return fin(); }
    return false;
}
}
