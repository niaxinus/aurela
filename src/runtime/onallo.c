/*
 * Az Aurela futtatókörnyezete – önálló mód (KÍSÉRLETI): `aurela build --cel onallo`.
 *
 * A program libc nélkül fut: a mag réteg (mag.c: ARC, string, lista, szótár, hibák) mellé ez a
 * fájl adja azt a keveset, amit a mag a libc-től várna – a belépési pontot (_start), a
 * rendszerhívásokat, a memóriafoglalót, a szöveg- és memóriafüggvényeket, a kiírást (pufferelt
 * write), a számok szöveggé alakítását (pontos %g) és vissza (strtod), és egy qsort-ot.
 * Csak x86-64 Linuxon; egyszálú (nincs async réteg); a matematikai könyvtár (sin, exp …) nincs.
 */
#include "aurela_rt.h"
#include <stdarg.h>
#include <wctype.h>

/* ---- rendszerhívások ---- */

static long rh(long n, long a, long b, long c, long d, long e, long f) {
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return ret;
}

static int hibakod;
int *__errno_location(void) { return &hibakod; }

static long rh_ir(int fd, const void *p, size_t n) { return rh(1, fd, (long)p, (long)n, 0, 0, 0); }

static void *rh_mmap(size_t n) {
    long r = rh(9, 0, (long)n, 3 /* PROT_READ|PROT_WRITE */, 0x22 /* MAP_PRIVATE|MAP_ANONYMOUS */, -1, 0);
    return (r < 0 && r > -4096) ? NULL : (void *)r;
}

/* ---- memória- és szövegfüggvények (a fordító ne alakítsa őket vissza memcpy-hívássá) ---- */

#define NB __attribute__((no_builtin))

/* a mai x86-64 processzorokon a rep movsb / rep stosb gyors (ERMS) */
NB void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

NB void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    if (a < b || a >= b + n) {
        return memcpy(d, s, n);
    } else {
        a += n;
        b += n;
        while (n--) *--a = *--b;
    }
    return d;
}

NB void *memset(void *d, int c, size_t n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

NB int memcmp(const void *x, const void *y, size_t n) {
    const unsigned char *a = x, *b = y;
    for (; n; n--, a++, b++)
        if (*a != *b) return *a - *b;
    return 0;
}

NB int bcmp(const void *x, const void *y, size_t n) { return memcmp(x, y, n); }

NB size_t strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

NB int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

char *(strpbrk)(const char *s, const char *halmaz) {
    for (; *s; s++)
        for (const char *h = halmaz; *h; h++)
            if (*s == *h) return (char *)s;
    return NULL;
}

void *memmem(const void *hs, size_t n, const void *nd, size_t m) {
    const unsigned char *h = hs;
    if (m == 0) return (void *)hs;
    for (size_t i = 0; i + m <= n; i++)
        if (h[i] == *(const unsigned char *)nd && memcmp(h + i, nd, m) == 0) return (void *)(h + i);
    return NULL;
}

/* ---- memóriafoglaló: méretosztályok (16 … 4096 bájt) szabad listákkal, a nagy blokkok
 * közvetlenül mmap-pel; minden blokk előtt 16 bájtos fejléc (az osztály vagy a méret) ---- */

#define OSZTALYOK 9 /* 16, 32, … 4096 */
static void *szabad[OSZTALYOK];
static char *tar, *tar_veg;

/* a felszabadított nagy blokkok kis gyorsítótára: újrafoglaláskor nem kell új lapokat kérni
 * (és laphibákkal feltölteni) a kerneltől */
#define NAGY_TAR 16
static char *nagy_blokk[NAGY_TAR];
static size_t nagy_db;

static int osztaly(size_t n) {
    size_t m = 16;
    for (int i = 0; i < OSZTALYOK; i++, m <<= 1)
        if (n <= m) return i;
    return -1;
}

void *malloc(size_t n) {
    int o = osztaly(n);
    if (o < 0) {
        size_t teljes = (n + 16 + 4095) & ~(size_t)4095;
        for (size_t i = 0; i < nagy_db; i++) {
            size_t m = *(size_t *)nagy_blokk[i];
            if (m >= teljes && m <= 2 * teljes) {
                char *p = nagy_blokk[i];
                nagy_blokk[i] = nagy_blokk[--nagy_db];
                return p + 16;
            }
        }
        char *p = rh_mmap(teljes);
        if (!p) return NULL;
        *(size_t *)p = teljes; /* nagy blokk: a fejlécben a leképzés mérete (≥ 8192) */
        return p + 16;
    }
    if (szabad[o]) {
        void *p = szabad[o];
        szabad[o] = *(void **)p;
        return p;
    }
    size_t meret = (size_t)16 << o;
    if (tar + meret + 16 > tar_veg) {
        tar = rh_mmap(1 << 20);
        if (!tar) return NULL;
        tar_veg = tar + (1 << 20);
    }
    char *p = tar;
    tar += meret + 16;
    *(size_t *)p = (size_t)o;
    return p + 16;
}

static size_t blokk_meret(void *p) {
    size_t f = *(size_t *)((char *)p - 16);
    return f < OSZTALYOK ? (size_t)16 << f : f - 16;
}

void free(void *p) {
    if (!p) return;
    size_t f = *(size_t *)((char *)p - 16);
    if (f < OSZTALYOK) {
        *(void **)p = szabad[f];
        szabad[f] = p;
    } else if (nagy_db < NAGY_TAR && f <= ((size_t)64 << 20)) {
        nagy_blokk[nagy_db++] = (char *)p - 16;
    } else {
        rh(11, (long)((char *)p - 16), (long)f, 0, 0, 0, 0); /* munmap */
    }
}

void *calloc(size_t n, size_t m) {
    void *p = malloc(n * m);
    if (p) memset(p, 0, n * m);
    return p;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    size_t regi = blokk_meret(p);
    if (n <= regi) return p;
    size_t f = *(size_t *)((char *)p - 16);
    if (f >= OSZTALYOK) {
        /* nagy blokk: mremap (MREMAP_MAYMOVE), a tartalom másolása nélkül */
        size_t teljes = (n + n / 2 + 16 + 4095) & ~(size_t)4095;
        long r = rh(25, (long)((char *)p - 16), (long)f, (long)teljes, 1, 0, 0);
        if (r > 0 || r < -4095) {
            *(size_t *)r = teljes;
            return (char *)r + 16;
        }
    }
    void *q = malloc(n);
    if (!q) return NULL;
    memcpy(q, p, regi);
    free(p);
    return q;
}

/* ---- kiírás: a szabványos kimenet pufferelt, a hibakimenet közvetlen ---- */

/* valódi (nullázott) FILE-szerkezetek: a glibc putc-makrója a pufferüket nézi, és mivel az
 * üres, mindig az __overflow-t hívja */
static FILE ki_fajl, hiba_fajl;
FILE *stdout = &ki_fajl;
FILE *stderr = &hiba_fajl;
static char kimenet[1 << 16];
static size_t kimenet_db;

static void kiurit(void) {
    size_t i = 0;
    while (i < kimenet_db) {
        long n = rh_ir(1, kimenet + i, kimenet_db - i);
        if (n <= 0) break;
        i += (size_t)n;
    }
    kimenet_db = 0;
}

static void ir(FILE *f, const char *p, size_t n) {
    if (f == stdout) {
        if (kimenet_db + n > sizeof kimenet) kiurit();
        if (n >= sizeof kimenet) {
            rh_ir(1, p, n);
            return;
        }
        memcpy(kimenet + kimenet_db, p, n);
        kimenet_db += n;
    } else {
        kiurit();
        rh_ir(2, p, n);
    }
}

int fflush(FILE *f) {
    (void)f;
    kiurit();
    return 0;
}
size_t fwrite(const void *p, size_t m, size_t n, FILE *f) {
    ir(f, p, m * n);
    return n;
}
void flockfile(FILE *f) { (void)f; }
void funlockfile(FILE *f) { (void)f; }
int __overflow(FILE *f, int c) {
    char ch = (char)c;
    ir(f, &ch, 1);
    return c;
}

void exit(int kod) {
    aur_report();
    kiurit();
    for (;;) rh(231, kod, 0, 0, 0, 0, 0); /* exit_group */
}

int pause(void) { return (int)rh(34, 0, 0, 0, 0, 0, 0); }

time_t time(time_t *t) {
    long ts[2] = {0, 0};
    rh(228, 0 /* CLOCK_REALTIME */, (long)ts, 0, 0, 0, 0);
    if (t) *t = ts[0];
    return ts[0];
}

static char **kornyezet;
char *getenv(const char *nev) {
    size_t n = strlen(nev);
    for (char **e = kornyezet; e && *e; e++)
        if (memcmp(*e, nev, n) == 0 && (*e)[n] == '=') return *e + n + 1;
    return NULL;
}

/* ---- lebegőpontos szám szöveggé: pontos tizedes kifejtés nagy egésszel ----
 * A double m · 2^e alakú, így a pontos értéke véges tizedes tört: e ≥ 0 esetén m · 2^e,
 * különben m · 5^-e / 10^-e. Ebből a %.Pg kerekítése (felénél párosra) pontos. */

typedef struct {
    uint32_t d[140]; /* 10^9 alapú számjegyek, kis végű */
    int n;
} nagy;

static void nagy_szor(nagy *a, uint32_t k) {
    uint64_t atvitel = 0;
    for (int i = 0; i < a->n; i++) {
        uint64_t v = (uint64_t)a->d[i] * k + atvitel;
        a->d[i] = (uint32_t)(v % 1000000000u);
        atvitel = v / 1000000000u;
    }
    while (atvitel) {
        a->d[a->n++] = (uint32_t)(atvitel % 1000000000u);
        atvitel /= 1000000000u;
    }
}

/* a nagy egész tizedes számjegyei (vezető nullák nélkül); a számjegyek száma */
static int nagy_jegyek(const nagy *a, char *ki) {
    int n = 0;
    for (int i = a->n - 1; i >= 0; i--) {
        char t[9];
        uint32_t v = a->d[i];
        for (int k = 8; k >= 0; k--) t[k] = (char)('0' + v % 10), v /= 10;
        int k = 0;
        if (n == 0)
            while (k < 8 && t[k] == '0') k++;
        for (; k < 9; k++) ki[n++] = t[k];
    }
    if (n == 0) ki[n++] = '0';
    return n;
}

/* %.Pg (a jel nélkül), a ki pufferbe; a hossz */
static int formaz_g(double x, int p, char *ki) {
    if (p <= 0) p = 1;
    if (x != x) return (int)(memcpy(ki, "nan", 3), 3);
    if (x == __builtin_inf()) return (int)(memcpy(ki, "inf", 3), 3);
    if (x == 0) return (ki[0] = '0', 1);
    uint64_t bitek;
    memcpy(&bitek, &x, 8);
    int kitevo = (int)((bitek >> 52) & 0x7ff);
    uint64_t m = bitek & ((1ull << 52) - 1);
    int e;
    if (kitevo == 0) e = -1074;
    else m |= 1ull << 52, e = kitevo - 1075;
    nagy a = {{0}, 0};
    a.d[a.n++] = (uint32_t)(m % 1000000000u);
    m /= 1000000000u;
    while (m) a.d[a.n++] = (uint32_t)(m % 1000000000u), m /= 1000000000u;
    int k = 0; /* a tizedesvessző balra tolása */
    if (e >= 0) {
        for (; e >= 29; e -= 29) nagy_szor(&a, 1u << 29);
        nagy_szor(&a, 1u << e);
    } else {
        k = -e;
        int r = k;
        for (; r >= 13; r -= 13) nagy_szor(&a, 1220703125u); /* 5^13 */
        uint32_t p5 = 1;
        while (r--) p5 *= 5;
        nagy_szor(&a, p5);
    }
    static char jegy[1200];
    int L = nagy_jegyek(&a, jegy);
    int X = L - 1 - k; /* az első jegy helyiértéke */
    /* kerekítés p jegyre, felénél párosra */
    if (L > p) {
        int fel = 0;
        if (jegy[p] > '5') fel = 1;
        else if (jegy[p] == '5') {
            fel = (jegy[p - 1] - '0') & 1;
            for (int i = p + 1; i < L; i++)
                if (jegy[i] != '0') fel = 1;
        }
        L = p;
        if (fel) {
            int i = p - 1;
            while (i >= 0 && jegy[i] == '9') jegy[i--] = '0';
            if (i < 0) {
                memmove(jegy + 1, jegy, (size_t)p);
                jegy[0] = '1';
                X++;
            } else {
                jegy[i]++;
            }
        }
    }
    while (L > 1 && jegy[L - 1] == '0') L--; /* a %g elhagyja a záró nullákat */
    int n = 0;
    if (X < -4 || X >= p) {
        ki[n++] = jegy[0];
        if (L > 1) {
            ki[n++] = '.';
            for (int i = 1; i < L; i++) ki[n++] = jegy[i];
        }
        ki[n++] = 'e';
        ki[n++] = X < 0 ? '-' : '+';
        int ax = X < 0 ? -X : X;
        if (ax >= 100) ki[n++] = (char)('0' + ax / 100);
        ki[n++] = (char)('0' + ax / 10 % 10);
        ki[n++] = (char)('0' + ax % 10);
    } else if (X < 0) {
        ki[n++] = '0';
        ki[n++] = '.';
        for (int i = -1; i > X; i--) ki[n++] = '0';
        for (int i = 0; i < L; i++) ki[n++] = jegy[i];
    } else {
        for (int i = 0; i <= X; i++) ki[n++] = i < L ? jegy[i] : '0';
        if (L > X + 1) {
            ki[n++] = '.';
            for (int i = X + 1; i < L; i++) ki[n++] = jegy[i];
        }
    }
    return n;
}

/* ---- snprintf: a mag által használt alakok (%d %i %u %x %c %s %p %g, l / ll / z, %.*s, %.*g) ---- */

typedef struct {
    char *p;
    size_t kap, n;
} cel;

static void tesz(cel *c, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++, c->n++)
        if (c->n + 1 < c->kap) c->p[c->n] = s[i];
}

static void szam(cel *c, unsigned long long v, int alap, int negativ, int szel, char kitolt) {
    char t[32];
    int n = 0;
    do t[n++] = "0123456789abcdef"[v % (unsigned)alap], v /= (unsigned)alap;
    while (v);
    int teljes = n + negativ;
    if (negativ && kitolt == '0') tesz(c, "-", 1);
    for (; teljes < szel; teljes++) tesz(c, &kitolt, 1);
    if (negativ && kitolt != '0') tesz(c, "-", 1);
    while (n) tesz(c, &t[--n], 1);
}

int vsnprintf(char *buf, size_t kap, const char *f, va_list ap) {
    cel c = {buf, kap, 0};
    for (; *f; f++) {
        if (*f != '%') {
            tesz(&c, f, 1);
            continue;
        }
        f++;
        char kitolt = ' ';
        if (*f == '0') kitolt = '0', f++;
        int szel = 0, pont = -1;
        while (*f >= '0' && *f <= '9') szel = szel * 10 + (*f++ - '0');
        if (*f == '.') {
            f++;
            pont = 0;
            if (*f == '*') pont = va_arg(ap, int), f++;
            else
                while (*f >= '0' && *f <= '9') pont = pont * 10 + (*f++ - '0');
        }
        int hossz = 0;
        while (*f == 'l' || *f == 'z') hossz++, f++;
        switch (*f) {
        case 'd': case 'i': {
            long long v = hossz ? va_arg(ap, long long) : va_arg(ap, int);
            szam(&c, v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v, 10, v < 0, szel, kitolt);
            break;
        }
        case 'u': case 'x': {
            unsigned long long v = hossz ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
            szam(&c, v, *f == 'x' ? 16 : 10, 0, szel, kitolt);
            break;
        }
        case 'p': {
            tesz(&c, "0x", 2);
            szam(&c, (unsigned long long)(uintptr_t)va_arg(ap, void *), 16, 0, 0, ' ');
            break;
        }
        case 'c': {
            char ch = (char)va_arg(ap, int);
            tesz(&c, &ch, 1);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            size_t n = strlen(s);
            if (pont >= 0 && (size_t)pont < n) n = (size_t)pont;
            tesz(&c, s, n);
            break;
        }
        case 'g': {
            double x = va_arg(ap, double);
            char t[1300];
            if (x < 0 || (x == 0 && 1 / x < 0)) tesz(&c, "-", 1), x = -x;
            tesz(&c, t, (size_t)formaz_g(x, pont < 0 ? 6 : pont, t));
            break;
        }
        case '%': tesz(&c, "%", 1); break;
        default: tesz(&c, "?", 1);
        }
    }
    if (kap) c.p[c.n < kap ? c.n : kap - 1] = 0;
    return (int)c.n;
}

int snprintf(char *buf, size_t kap, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(buf, kap, f, ap);
    va_end(ap);
    return n;
}

int fprintf(FILE *fp, const char *f, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    ir(fp, buf, (size_t)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
    return n;
}

/* ---- szövegből szám ---- */

static int ures(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

long long strtoll(const char *s, char **veg, int alap) {
    const char *p = s;
    while (ures(*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((alap == 0 || alap == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2, alap = 16;
    else if (alap == 0) alap = p[0] == '0' ? 8 : 10;
    unsigned long long v = 0, hatar = neg ? 9223372036854775808ull : 9223372036854775807ull;
    int volt = 0, tul = 0;
    for (;; p++) {
        int j = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'z' ? *p - 'a' + 10 : *p >= 'A' && *p <= 'Z' ? *p - 'A' + 10 : 99;
        if (j >= alap) break;
        volt = 1;
        if (v > (hatar - (unsigned)j) / (unsigned)alap) tul = 1;
        else v = v * (unsigned)alap + (unsigned)j;
    }
    if (veg) *veg = (char *)(volt ? p : s);
    if (tul) {
        hibakod = ERANGE;
        return neg ? (long long)(-9223372036854775807ll - 1) : 9223372036854775807ll;
    }
    return neg ? (long long)(0ull - v) : (long long)v;
}

/* tizedes szöveg → double: legfeljebb 19 értékes jegy és 80 bites köztes érték (kísérleti: ritkán
 * egy egységnyivel eltérhet a pontosan kerekítettől) */
double strtod(const char *s, char **veg) {
    const char *p = s;
    while (ures(*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((p[0] | 32) == 'i' && (p[1] | 32) == 'n' && (p[2] | 32) == 'f') {
        if (veg) *veg = (char *)p + 3;
        return neg ? -__builtin_inf() : __builtin_inf();
    }
    if ((p[0] | 32) == 'n' && (p[1] | 32) == 'a' && (p[2] | 32) == 'n') {
        if (veg) *veg = (char *)p + 3;
        return __builtin_nan("");
    }
    unsigned long long m = 0;
    int jegyek = 0, kit = 0, volt = 0;
    for (; *p >= '0' && *p <= '9'; p++, volt = 1) {
        if (jegyek < 19) m = m * 10 + (unsigned)(*p - '0'), jegyek += m != 0;
        else kit++;
    }
    if (*p == '.') {
        p++;
        for (; *p >= '0' && *p <= '9'; p++, volt = 1)
            if (jegyek < 19) m = m * 10 + (unsigned)(*p - '0'), jegyek += m != 0, kit--;
    }
    if (!volt) {
        if (veg) *veg = (char *)s;
        return 0;
    }
    if ((*p | 32) == 'e') {
        const char *q = p + 1;
        int en = 0, ev = 0, ejegy = 0;
        if (*q == '+' || *q == '-') en = *q++ == '-';
        for (; *q >= '0' && *q <= '9'; q++, ejegy = 1)
            if (ev < 100000) ev = ev * 10 + (*q - '0');
        if (ejegy) kit += en ? -ev : ev, p = q;
    }
    if (veg) *veg = (char *)p;
    long double v = (long double)m, t = 10.0L;
    int ak = kit < 0 ? -kit : kit;
    long double h = 1.0L;
    for (; ak; ak >>= 1, t *= t)
        if (ak & 1) h *= t;
    v = kit < 0 ? v / h : v * h;
    return neg ? -(double)v : (double)v;
}

float strtof(const char *s, char **veg) { return (float)strtod(s, veg); }

/* ---- kis- és nagybetű: ASCII, Latin-1, Latin bővített A (az ő és az ű is) ---- */

wint_t towupper(wint_t c) {
    if (c >= 'a' && c <= 'z') return c - 32;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149) {
        int paros_nagy = !((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E));
        if (paros_nagy ? (c & 1) : !(c & 1)) return c - 1;
    }
    return c;
}

wint_t towlower(wint_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149) {
        int paros_nagy = !((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E));
        if (paros_nagy ? !(c & 1) : (c & 1)) return c + 1;
    }
    return c;
}

/* ---- rendezés: kupacrendezés (a qsort sem stabil) ---- */

static void csere(char *a, char *b, size_t m) {
    for (size_t i = 0; i < m; i++) {
        char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

static void sullyeszt(char *t, size_t i, size_t n, size_t m, int (*h)(const void *, const void *)) {
    for (;;) {
        size_t l = 2 * i + 1, nagyobb = i;
        if (l < n && h(t + l * m, t + nagyobb * m) > 0) nagyobb = l;
        if (l + 1 < n && h(t + (l + 1) * m, t + nagyobb * m) > 0) nagyobb = l + 1;
        if (nagyobb == i) return;
        csere(t + i * m, t + nagyobb * m, m);
        i = nagyobb;
    }
}

void qsort(void *alap, size_t n, size_t m, int (*h)(const void *, const void *)) {
    char *t = alap;
    for (size_t i = n / 2; i-- > 0;) sullyeszt(t, i, n, m, h);
    for (size_t v = n; v > 1; v--) {
        csere(t, t + (v - 1) * m, m);
        sullyeszt(t, 0, v - 1, m, h);
    }
}

/* ---- kerekítés libm nélkül (a math.lefele / felfele / kerekit / gyok) ---- */

double floor(double x) {
    if (!(x > -4503599627370496.0 && x < 4503599627370496.0)) return x;
    double t = (double)(long long)x;
    return t > x ? t - 1 : t;
}
double ceil(double x) { return -floor(-x); }
double round(double x) {
    if (!(x > -4503599627370496.0 && x < 4503599627370496.0)) return x;
    return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5);
}
double sqrt(double x) {
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}

/* ---- az async réteg helyett: egy szál, nincs ütemező ---- */

void aur_state_lock(int64_t m) { (void)m; }
void aur_state_unlock(int64_t m) { (void)m; }
void __stack_chk_fail(void) {
    rh_ir(2, "veremsérülés\n", 14);
    exit(134);
}

void aur_user_main(void);

__attribute__((used)) static void onallo_indit(long *sp) {
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    kornyezet = argv + argc + 1;
    aur_user_main();
    exit(0);
}

__asm__(".text\n.global _start\n_start:\n  xor %rbp, %rbp\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call onallo_indit\n  hlt\n");
