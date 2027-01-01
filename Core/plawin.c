/* PlaWin core: PE32 loader, x86-32 integer interpreter, tiny Win32 layer.
   No JIT, so it needs no special iOS permissions. */
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plawin.h"

#define MEM_SIZE   (64u << 20)
#define API_BASE   0xF0000000u
#define MAX_API    512
#define MAX_STEPS  500000000ull

enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };

typedef struct {
    uint8_t *mem;
    uint32_t r[8], eip;
    int cf, zf, sf, of, pf, df;
    char api[MAX_API][64];
    int napi, exit_code, done;
    char *out;
    int out_size, out_len;
    jmp_buf fail;
} VM;

static void put(VM *v, const char *s, int n) {
    for (int i = 0; i < n && v->out_len < v->out_size - 1; i++)
        v->out[v->out_len++] = s[i];
    v->out[v->out_len] = 0;
}

static void die(VM *v, const char *fmt, ...) {
    char b[200];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    put(v, "\n[PlaWin] ", 10);
    put(v, b, (int)strlen(b));
    put(v, "\n", 1);
    longjmp(v->fail, 1);
}

/* ---- memory (every access is bounds checked) ---- */
static uint8_t *ptr(VM *v, uint32_t a, uint32_t n) {
    if (a < 0x1000 || a >= MEM_SIZE || n > MEM_SIZE - a)
        die(v, "bad memory access 0x%08x at eip 0x%08x", a, v->eip);
    return v->mem + a;
}
static uint32_t rd(VM *v, uint32_t a, int sz) {
    uint8_t *p = ptr(v, a, (uint32_t)sz);
    uint32_t x = 0;
    for (int i = 0; i < sz; i++) x |= (uint32_t)p[i] << (8 * i);
    return x;
}
static void wr(VM *v, uint32_t a, uint32_t x, int sz) {
    uint8_t *p = ptr(v, a, (uint32_t)sz);
    for (int i = 0; i < sz; i++) p[i] = (uint8_t)(x >> (8 * i));
}
static uint32_t fetch(VM *v, int sz) {
    uint32_t x = rd(v, v->eip, sz);
    v->eip += (uint32_t)sz;
    return x;
}
static void push(VM *v, uint32_t x) { v->r[ESP] -= 4; wr(v, v->r[ESP], x, 4); }
static uint32_t pop(VM *v) { uint32_t x = rd(v, v->r[ESP], 4); v->r[ESP] += 4; return x; }

/* ---- registers and ModRM ---- */
static uint32_t mask(int sz) { return sz == 4 ? 0xFFFFFFFFu : (1u << (sz * 8)) - 1; }
static uint32_t sbit(int sz) { return 1u << (sz * 8 - 1); }
static uint32_t sext(uint32_t x, int sz) { return (x & sbit(sz)) ? x | ~mask(sz) : x & mask(sz); }

static uint32_t getreg(VM *v, int i, int sz) {
    if (sz == 1) return (i < 4 ? v->r[i] : v->r[i - 4] >> 8) & 0xFF;
    return v->r[i] & mask(sz);
}
static void setreg(VM *v, int i, uint32_t x, int sz) {
    if (sz == 4) v->r[i] = x;
    else if (sz == 2) v->r[i] = (v->r[i] & 0xFFFF0000u) | (x & 0xFFFF);
    else if (i < 4) v->r[i] = (v->r[i] & ~0xFFu) | (x & 0xFF);
    else v->r[i - 4] = (v->r[i - 4] & ~0xFF00u) | ((x & 0xFF) << 8);
}

typedef struct { int reg, rm, is_mem; uint32_t addr; } ModRM;

static ModRM modrm(VM *v) {
    uint32_t b = fetch(v, 1);
    int mod = b >> 6;
    ModRM m = { (b >> 3) & 7, b & 7, mod != 3, 0 };
    if (!m.is_mem) return m;
    uint32_t a = 0;
    if (m.rm == 4) {
        uint32_t s = fetch(v, 1);
        int idx = (s >> 3) & 7, base = s & 7;
        if (idx != 4) a = v->r[idx] << (s >> 6);
        if (base == 5 && mod == 0) a += fetch(v, 4);
        else a += v->r[base];
    } else if (m.rm == 5 && mod == 0) {
        a = fetch(v, 4);
    } else {
        a = v->r[m.rm];
    }
    if (mod == 1) a += sext(fetch(v, 1), 1);
    if (mod == 2) a += fetch(v, 4);
    m.addr = a;
    return m;
}
static uint32_t getrm(VM *v, ModRM m, int sz) { return m.is_mem ? rd(v, m.addr, sz) : getreg(v, m.rm, sz); }
static void setrm(VM *v, ModRM m, uint32_t x, int sz) {
    if (m.is_mem) wr(v, m.addr, x, sz);
    else setreg(v, m.rm, x, sz);
}

/* ---- flags and ALU ---- */
static void szp(VM *v, uint32_t x, int sz) {
    x &= mask(sz);
    v->zf = x == 0;
    v->sf = (x & sbit(sz)) != 0;
    uint8_t p = (uint8_t)x;
    p ^= p >> 4; p ^= p >> 2; p ^= p >> 1;
    v->pf = !(p & 1);
}
/* op: 0 add,1 or,2 adc,3 sbb,4 and,5 sub,6 xor,7 cmp */
static uint32_t alu(VM *v, int op, uint32_t a, uint32_t b, int sz) {
    uint32_t m = mask(sz), s = sbit(sz), r;
    a &= m; b &= m;
    int c = (op == 2 || op == 3) ? v->cf : 0;
    if (op == 0 || op == 2) {
        uint64_t t = (uint64_t)a + b + c;
        r = (uint32_t)t & m;
        v->cf = t > m;
        v->of = (~(a ^ b) & (a ^ r) & s) != 0;
    } else if (op == 3 || op == 5 || op == 7) {
        r = (a - b - c) & m;
        v->cf = (uint64_t)a < (uint64_t)b + c;
        v->of = ((a ^ b) & (a ^ r) & s) != 0;
    } else {
        r = op == 1 ? a | b : op == 4 ? a & b : a ^ b;
        v->cf = v->of = 0;
    }
    szp(v, r, sz);
    return r;
}
static uint32_t shift(VM *v, int op, uint32_t a, int n, int sz) {
    int bits = sz * 8;
    n &= 31;
    a &= mask(sz);
    if (!n) return a;
    uint32_t r = a;
    for (int i = 0; i < n; i++) {
        uint32_t hi = (r & sbit(sz)) != 0, lo = r & 1, oc = (uint32_t)v->cf;
        switch (op) {
        case 0: r = (r << 1) | hi; v->cf = (int)hi; break;              /* rol */
        case 1: r = (r >> 1) | (lo << (bits - 1)); v->cf = (int)lo; break; /* ror */
        case 2: r = (r << 1) | oc; v->cf = (int)hi; break;              /* rcl */
        case 3: r = (r >> 1) | (oc << (bits - 1)); v->cf = (int)lo; break; /* rcr */
        case 4: case 6: r <<= 1; v->cf = (int)hi; break;                /* shl */
        case 5: r >>= 1; v->cf = (int)lo; break;                        /* shr */
        case 7: r = (r >> 1) | (hi << (bits - 1)); v->cf = (int)lo; break; /* sar */
        }
        r &= mask(sz);
    }
    int top = (r & sbit(sz)) != 0;
    if (op == 0 || op == 2 || op == 4 || op == 6) v->of = top ^ v->cf;
    else if (op == 5) v->of = (a & sbit(sz)) != 0;
    else if (op == 7) v->of = 0;
    else v->of = top ^ ((r >> (bits - 2)) & 1);
    if (op >= 4) szp(v, r, sz);
    return r;
}
static int cond(VM *v, int c) {
    int r = 0;
    switch (c >> 1) {
    case 0: r = v->of; break;
    case 1: r = v->cf; break;
    case 2: r = v->zf; break;
    case 3: r = v->cf || v->zf; break;
    case 4: r = v->sf; break;
    case 5: r = v->pf; break;
    case 6: r = v->sf != v->of; break;
    case 7: r = v->zf || v->sf != v->of; break;
    }
    return (c & 1) ? !r : r;
}
static uint32_t imul2(VM *v, uint32_t a, uint32_t b, int sz) {
    int64_t t = (int64_t)(int32_t)sext(a, sz) * (int32_t)sext(b, sz);
    v->cf = v->of = t != (int64_t)(int32_t)sext((uint32_t)t, sz);
    return (uint32_t)t;
}
/* F6/F7 group: mul, imul, div, idiv on the accumulator */
static void muldiv(VM *v, int op, uint32_t x, int sz) {
    int bits = sz * 8;
    uint64_t lo = getreg(v, EAX, sz);
    uint64_t hi = sz == 1 ? getreg(v, 4 /* AH */, 1) : getreg(v, EDX, sz);
    uint64_t nlo, nhi;
    if (op == 4 || op == 5) {
        uint64_t p = op == 4 ? lo * x
            : (uint64_t)((int64_t)(int32_t)sext((uint32_t)lo, sz) * (int32_t)sext(x, sz));
        nlo = p & mask(sz);
        nhi = (p >> bits) & mask(sz);
        uint64_t ext = (op == 5 && (nlo & sbit(sz))) ? mask(sz) : 0;
        v->cf = v->of = nhi != ext;
    } else {
        if (!x) die(v, "divide by zero");
        uint64_t n = (hi << bits) | lo;
        if (op == 6) {
            uint64_t q = n / x;
            if (q > mask(sz)) die(v, "divide overflow");
            nlo = q;
            nhi = n % x;
        } else {
            int64_t sn = sz == 4 ? (int64_t)n : sz == 2 ? (int32_t)n : (int16_t)n;
            int64_t d = (int32_t)sext(x, sz);
            if (d == -1 && sn == INT64_MIN) die(v, "divide overflow");
            int64_t q = sn / d;
            if (q > (int64_t)(mask(sz) >> 1) || q < -(int64_t)sbit(sz)) die(v, "divide overflow");
            nlo = (uint64_t)q;
            nhi = (uint64_t)(sn % d);
        }
    }
    setreg(v, EAX, (uint32_t)nlo, sz);
    setreg(v, sz == 1 ? 4 : EDX, (uint32_t)nhi, sz);
}

/* ---- Win32 functions (stdcall: callee pops arguments) ---- */
static uint32_t arg(VM *v, int i) { return rd(v, v->r[ESP] + 4u * (uint32_t)i, 4); }

static const char *cstr(VM *v, uint32_t a) {
    uint32_t n = 0;
    while (rd(v, a + n, 1)) n++;
    return (const char *)ptr(v, a, n + 1);
}

static void call_api(VM *v, int id) {
    const char *n = v->api[id];
    uint32_t ret = pop(v), res = 0;
    int argc = 0;
    if (!strcmp(n, "ExitProcess")) {
        v->exit_code = (int)arg(v, 0);
        v->done = 1;
        return;
    } else if (!strcmp(n, "GetStdHandle")) {
        res = arg(v, 0);
        argc = 1;
    } else if (!strcmp(n, "WriteFile") || !strcmp(n, "WriteConsoleA")) {
        uint32_t buf = arg(v, 1), len = arg(v, 2), written = arg(v, 3);
        put(v, (const char *)ptr(v, buf, len), (int)len);
        if (written) wr(v, written, len, 4);
        res = 1;
        argc = 5;
    } else if (!strcmp(n, "lstrlenA")) {
        res = (uint32_t)strlen(cstr(v, arg(v, 0)));
        argc = 1;
    } else if (!strcmp(n, "MessageBoxA")) {
        const char *text = cstr(v, arg(v, 1));
        const char *title = arg(v, 2) ? cstr(v, arg(v, 2)) : "Message";
        put(v, "[", 1);
        put(v, title, (int)strlen(title));
        put(v, "] ", 2);
        put(v, text, (int)strlen(text));
        put(v, "\n", 1);
        res = 1;
        argc = 4;
    } else {
        die(v, "unsupported Windows function: %s", n);
    }
    v->r[ESP] += 4u * (uint32_t)argc;
    v->r[EAX] = res;
    v->eip = ret;
}

/* ---- CPU ---- */
static void step(VM *v) {
    uint32_t start = v->eip, op;
    int sz = 4, rep = 0;
    for (;;) {
        op = fetch(v, 1);
        if (op == 0x66) sz = 2;
        else if (op == 0xF3 || op == 0xF2) rep = (int)op;
        else if (op == 0x3E || op == 0x2E || op == 0x26 || op == 0x36) continue;
        else break;
        if (v->eip - start > 14) die(v, "invalid instruction");
    }
    ModRM m;
    uint32_t a, b;

    /* add/or/adc/sbb/and/sub/xor/cmp */
    if (op < 0x40 && (op & 7) < 6) {
        int k = (int)op >> 3, f = op & 7, s = (f & 1) ? sz : 1;
        if (f < 4) {
            m = modrm(v);
            a = f < 2 ? getrm(v, m, s) : getreg(v, m.reg, s);
            b = f < 2 ? getreg(v, m.reg, s) : getrm(v, m, s);
            a = alu(v, k, a, b, s);
            if (k != 7) { if (f < 2) setrm(v, m, a, s); else setreg(v, m.reg, a, s); }
        } else {
            b = fetch(v, s);
            a = alu(v, k, getreg(v, EAX, s), b, s);
            if (k != 7) setreg(v, EAX, a, s);
        }
        return;
    }
    if (op >= 0x40 && op < 0x50) { /* inc/dec keep CF */
        int c = v->cf, i = op & 7;
        setreg(v, i, alu(v, op < 0x48 ? 0 : 5, getreg(v, i, sz), 1, sz), sz);
        v->cf = c;
        return;
    }
    if (op >= 0x50 && op < 0x58) { push(v, v->r[op & 7]); return; }
    if (op >= 0x58 && op < 0x60) { a = pop(v); v->r[op & 7] = a; return; }
    if (op >= 0x70 && op < 0x80) { a = sext(fetch(v, 1), 1); if (cond(v, op & 15)) v->eip += a; return; }
    if (op >= 0x91 && op < 0x98) {
        a = getreg(v, EAX, sz);
        setreg(v, EAX, getreg(v, op & 7, sz), sz);
        setreg(v, op & 7, a, sz);
        return;
    }
    if (op >= 0xB0 && op < 0xB8) { setreg(v, op & 7, fetch(v, 1), 1); return; }
    if (op >= 0xB8 && op < 0xC0) { setreg(v, op & 7, fetch(v, sz), sz); return; }

    int w = (op & 1) ? sz : 1; /* operand size for byte/word pairs */
    switch (op) {
    case 0x68: push(v, fetch(v, sz)); return;
    case 0x6A: push(v, sext(fetch(v, 1), 1)); return;
    case 0x69: case 0x6B:
        m = modrm(v);
        a = getrm(v, m, sz);
        b = op == 0x69 ? fetch(v, sz) : sext(fetch(v, 1), 1);
        setreg(v, m.reg, imul2(v, a, b, sz), sz);
        return;
    case 0x80: case 0x81: case 0x83: {
        int s = op == 0x80 ? 1 : sz;
        m = modrm(v);
        b = op == 0x83 ? sext(fetch(v, 1), 1) : fetch(v, s);
        a = alu(v, m.reg, getrm(v, m, s), b, s);
        if (m.reg != 7) setrm(v, m, a, s);
        return;
    }
    case 0x84: case 0x85:
        m = modrm(v);
        alu(v, 4, getrm(v, m, w), getreg(v, m.reg, w), w);
        return;
    case 0x86: case 0x87:
        m = modrm(v);
        a = getrm(v, m, w);
        setrm(v, m, getreg(v, m.reg, w), w);
        setreg(v, m.reg, a, w);
        return;
    case 0x88: case 0x89: m = modrm(v); setrm(v, m, getreg(v, m.reg, w), w); return;
    case 0x8A: case 0x8B: m = modrm(v); setreg(v, m.reg, getrm(v, m, w), w); return;
    case 0x8D: m = modrm(v); setreg(v, m.reg, m.addr, sz); return;
    case 0x8F: a = pop(v); m = modrm(v); setrm(v, m, a, 4); return;
    case 0x90: return;
    case 0x98:
        if (sz == 4) v->r[EAX] = sext(v->r[EAX], 2);
        else setreg(v, EAX, sext(v->r[EAX], 1), 2);
        return;
    case 0x99: setreg(v, EDX, (getreg(v, EAX, sz) & sbit(sz)) ? mask(sz) : 0, sz); return;
    case 0xA0: case 0xA1: a = fetch(v, 4); setreg(v, EAX, rd(v, a, w), w); return;
    case 0xA2: case 0xA3: a = fetch(v, 4); wr(v, a, getreg(v, EAX, w), w); return;
    case 0xA4: case 0xA5: case 0xAA: case 0xAB: { /* movs, stos */
        uint32_t d = v->df ? (uint32_t)-w : (uint32_t)w;
        if (rep && !v->r[ECX]) return;
        if (op < 0xAA) { wr(v, v->r[EDI], rd(v, v->r[ESI], w), w); v->r[ESI] += d; }
        else wr(v, v->r[EDI], getreg(v, EAX, w), w);
        v->r[EDI] += d;
        if (rep && --v->r[ECX]) v->eip = start;
        return;
    }
    case 0xA8: case 0xA9: alu(v, 4, getreg(v, EAX, w), fetch(v, w), w); return;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        m = modrm(v);
        int n = op < 0xD0 ? (int)fetch(v, 1) : op < 0xD2 ? 1 : (int)(v->r[ECX] & 31);
        setrm(v, m, shift(v, m.reg, getrm(v, m, w), n, w), w);
        return;
    }
    case 0xC2: a = fetch(v, 2); v->eip = pop(v); v->r[ESP] += a; return;
    case 0xC3: v->eip = pop(v); return;
    case 0xC6: case 0xC7: m = modrm(v); setrm(v, m, fetch(v, w), w); return;
    case 0xC9: v->r[ESP] = v->r[EBP]; v->r[EBP] = pop(v); return;
    case 0xE8: a = fetch(v, 4); push(v, v->eip); v->eip += a; return;
    case 0xE9: a = fetch(v, 4); v->eip += a; return;
    case 0xEB: a = sext(fetch(v, 1), 1); v->eip += a; return;
    case 0xF5: v->cf = !v->cf; return;
    case 0xF8: v->cf = 0; return;
    case 0xF9: v->cf = 1; return;
    case 0xFC: v->df = 0; return;
    case 0xFD: v->df = 1; return;
    case 0xF6: case 0xF7:
        m = modrm(v);
        if (m.reg < 2) { b = fetch(v, w); alu(v, 4, getrm(v, m, w), b, w); return; }
        a = getrm(v, m, w);
        if (m.reg == 2) setrm(v, m, ~a, w);
        else if (m.reg == 3) setrm(v, m, alu(v, 5, 0, a, w), w);
        else muldiv(v, m.reg, a, w);
        return;
    case 0xFE: case 0xFF:
        m = modrm(v);
        if (m.reg < 2) {
            int c = v->cf;
            setrm(v, m, alu(v, m.reg ? 5 : 0, getrm(v, m, w), 1, w), w);
            v->cf = c;
            return;
        }
        if (op == 0xFE) break;
        a = getrm(v, m, 4);
        if (m.reg == 2) { push(v, v->eip); v->eip = a; return; }
        if (m.reg == 4) { v->eip = a; return; }
        if (m.reg == 6) { push(v, a); return; }
        break;
    case 0x0F:
        op = fetch(v, 1);
        if (op >= 0x40 && op < 0x50) {
            m = modrm(v);
            a = getrm(v, m, sz);
            if (cond(v, op & 15)) setreg(v, m.reg, a, sz);
            return;
        }
        if (op >= 0x80 && op < 0x90) { a = fetch(v, 4); if (cond(v, op & 15)) v->eip += a; return; }
        if (op >= 0x90 && op < 0xA0) { m = modrm(v); setrm(v, m, (uint32_t)cond(v, op & 15), 1); return; }
        if (op == 0x1F) { modrm(v); return; }
        if (op == 0xAF) {
            m = modrm(v);
            setreg(v, m.reg, imul2(v, getreg(v, m.reg, sz), getrm(v, m, sz), sz), sz);
            return;
        }
        if (op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF) {
            int s = (op & 1) ? 2 : 1;
            m = modrm(v);
            a = getrm(v, m, s);
            setreg(v, m.reg, op >= 0xBE ? sext(a, s) : a, sz);
            return;
        }
        die(v, "unsupported instruction 0F %02x at 0x%08x", op, start);
    }
    die(v, "unsupported instruction %02x at 0x%08x", op, start);
}

/* ---- PE32 loader ---- */
static uint32_t le(const uint8_t *f, long len, long off, int sz, VM *v) {
    if (off < 0 || off > len - sz) die(v, "damaged .exe file");
    uint32_t x = 0;
    for (int i = 0; i < sz; i++) x |= (uint32_t)f[off + i] << (8 * i);
    return x;
}

static void load(VM *v, const uint8_t *f, long len) {
#define F(off, sz) le(f, len, (long)(off), sz, v)
    if (F(0, 2) != 0x5A4D) die(v, "not a Windows .exe");
    long pe = (long)F(0x3C, 4);
    if (F(pe, 4) != 0x4550) die(v, "not a PE file");
    if (F(pe + 4, 2) != 0x14C) die(v, "only 32-bit x86 programs are supported");
    int nsec = (int)F(pe + 6, 2);
    long opt = pe + 24, sec = opt + (long)F(pe + 20, 2);
    uint32_t entry = F(opt + 16, 4), base = F(opt + 28, 4), imp = F(opt + 104, 4);
    if (base < 0x10000 || base >= MEM_SIZE / 2) die(v, "unsupported image base");
    for (int i = 0; i < nsec; i++) {
        long h = sec + 40L * i;
        uint32_t vsize = F(h + 8, 4), va = F(h + 12, 4), rsize = F(h + 16, 4), raw = F(h + 20, 4);
        uint32_t n = vsize && vsize < rsize ? vsize : rsize;
        if (!n) continue;
        if ((long)raw > len || (long)n > len - (long)raw || va >= MEM_SIZE) die(v, "damaged section");
        memcpy(ptr(v, base + va, n), f + raw, n);
    }
    for (uint32_t d = base + imp; imp; d += 20) {
        uint32_t lookup = rd(v, d, 4), iat = rd(v, d + 16, 4);
        if (!iat) break;
        if (!lookup) lookup = iat;
        for (uint32_t i = 0;; i += 4) {
            uint32_t t = rd(v, base + lookup + i, 4);
            if (!t) break;
            if (v->napi >= MAX_API) die(v, "too many imports");
            if (t & 0x80000000u) snprintf(v->api[v->napi], 64, "#%u", t & 0xFFFF);
            else snprintf(v->api[v->napi], 64, "%s", cstr(v, base + t + 2));
            wr(v, base + iat + i, API_BASE + (uint32_t)v->napi, 4);
            v->napi++;
        }
    }
    v->eip = base + entry;
#undef F
}

int plawin_run(const char *path, char *out, int out_size) {
    if (!out || out_size < 1) return -1;
    out[0] = 0;
    VM *v = calloc(1, sizeof *v);
    if (!v) return -1;
    v->out = out;
    v->out_size = out_size;
    v->mem = calloc(1, MEM_SIZE);
    uint8_t *volatile file = NULL;
    volatile int result = -1;
    if (!v->mem) { put(v, "[PlaWin] out of memory", 22); goto end; }
    if (!setjmp(v->fail)) {
        FILE *fp = fopen(path, "rb");
        if (!fp) die(v, "cannot open file");
        fseek(fp, 0, SEEK_END);
        long len = ftell(fp);
        rewind(fp);
        if (len <= 0 || len > (long)MEM_SIZE / 2) { fclose(fp); die(v, "file is empty or too large"); }
        file = malloc((size_t)len);
        size_t got = file ? fread(file, 1, (size_t)len, fp) : 0;
        fclose(fp);
        if (got != (size_t)len) die(v, "cannot read file");
        load(v, file, len);
        v->r[ESP] = MEM_SIZE - 0x1000;
        push(v, API_BASE + MAX_API); /* return from entry point = exit */
        unsigned long long steps = 0;
        while (!v->done) {
            if (v->eip >= API_BASE) {
                uint32_t id = v->eip - API_BASE;
                if (id == MAX_API) { v->exit_code = (int)v->r[EAX]; break; }
                if (id >= (uint32_t)v->napi) die(v, "jump to invalid address");
                call_api(v, (int)id);
            } else {
                step(v);
            }
            if (++steps > MAX_STEPS) die(v, "stopped: instruction limit reached");
        }
        result = v->exit_code;
    }
end:
    free(file);
    free(v->mem);
    free(v);
    return result;
}
