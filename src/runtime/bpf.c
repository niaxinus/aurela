/*
 * Az Aurela futtatókörnyezete – bpf réteg: a programba ágyazott BPF-programok betöltése és a
 * BPF-mapek elérése közvetlen bpf() rendszerhívással (libbpf és kernelfejlécek nélkül, így a
 * musl-lal szerkesztett statikus binárisban is működik).
 *
 * A leírást a fordító készíti (src/bpf.rs, `tabla_ir`): programonként az utasítások, a
 * map-áthelyezések (utasítás sorszáma, map sorszáma), a típus ("xdp" vagy
 * "tracepoint/<kategória>/<név>") és a név; mapenként a kulcs és az érték mérete, az elemszám.
 * A mapek az első használatkor jönnek létre (betöltéskor vagy amikor a natív kód eléri őket),
 * így a kernelbeli program és a vezérlő ugyanazt a mapet látja.
 */
#include "aurela_rt.h"
#include <ctype.h>
#include <net/if.h>
#include <sys/syscall.h>

#ifndef SYS_bpf
#define SYS_bpf 321
#endif
#ifndef SYS_perf_event_open
#define SYS_perf_event_open 298
#endif

typedef struct {
    const uint8_t *kod;
    int64_t utasitasok;
    const int64_t *rel; /* párok: utasítás sorszáma, map sorszáma */
    int64_t relszam;
    const char *tipus;
    const char *nev;
    const uint32_t *func_info; /* párok: utasítás, FUNC típus (BTF) */
    int64_t func_info_db;
    const uint32_t *line_info; /* négyesek: utasítás, fájlnév, sorszöveg, sor << 10 | oszlop */
    int64_t line_info_db;
} bpf_prog_leiro;

typedef struct {
    int64_t kulcs_meret, ertek_meret, max;
    int64_t jelzok; /* 1: előjeles kulcs, 2: előjeles érték, 4: bool kulcs, 8: u64 kulcs */
    const char *nev;
} bpf_map_leiro;

extern const bpf_prog_leiro aur_bpf_programok[];
extern const int64_t aur_bpf_programszam;
extern const bpf_map_leiro aur_bpf_mapok[];
extern const int64_t aur_bpf_mapszam;
extern const uint8_t aur_bpf_btf[];
extern const int64_t aur_bpf_btf_meret;

/* a bpf() parancsai és állandói (linux/bpf.h) */
enum {
    MAP_CREATE = 0,
    MAP_LOOKUP_ELEM = 1,
    MAP_UPDATE_ELEM = 2,
    MAP_DELETE_ELEM = 3,
    MAP_GET_NEXT_KEY = 4,
    PROG_LOAD = 5,
    BTF_LOAD = 18,
    LINK_CREATE = 28,
};
enum {
    MAP_TYPE_HASH = 1,
    MAP_TYPE_RINGBUF = 27,
    PROG_TYPE_TRACEPOINT = 5,
    PROG_TYPE_XDP = 6,
    PROG_TYPE_LSM = 29,
    PROG_TYPE_STRUCT_OPS = 27,
    MAP_TYPE_STRUCT_OPS = 26,
    ATTACH_STRUCT_OPS = 44,
    MAP_F_LINK = 1 << 13,
    ATTACH_LSM_MAC = 27,
    ATTACH_XDP = 37,
    RAW_TRACEPOINT_OPEN = 17,
};
int64_t aur_ido_most(void); /* async réteg */
#define MEZO_JEL 0x80000000u /* az áthelyezés célja egy kernelstruktúra mezője (src/bpf.rs) */
extern const char *const aur_bpf_mezok[];

/* union bpf_attr: a használt mezők a helyükön, a többi nulla (a kernel ezt ellenőrzi is) */
typedef union {
    uint8_t b[160];
    uint64_t igazit;
} bpf_attr;

static void put32(bpf_attr *a, int off, uint32_t v) { memcpy(a->b + off, &v, 4); }
static void put64(bpf_attr *a, int off, uint64_t v) { memcpy(a->b + off, &v, 8); }
static long bpf_hivas(int cmd, bpf_attr *a) { return syscall(SYS_bpf, cmd, a, sizeof *a); }

static const char *jog_tipp(int e) {
    return (e == EPERM || e == EACCES) ? " (root jog vagy CAP_BPF / CAP_NET_ADMIN kell)" : "";
}

/* a kernelbeli név: a teljes név utolsó tagja, legfeljebb 15 karakter [A-Za-z0-9_] */
static void nev16(char ki[16], const char *teljes) {
    const char *p = strrchr(teljes, '.');
    p = p ? p + 1 : teljes;
    int n = 0;
    memset(ki, 0, 16);
    for (; *p && n < 15; p++) ki[n++] = (isalnum((unsigned char)*p) || *p == '_') ? *p : '_';
}

/* ---- mapek ---- */

static pthread_mutex_t map_zar = PTHREAD_MUTEX_INITIALIZER;
static int *map_fdk;

/* a map fájlleírója (az első híváskor létrehozza); hibánál -1, az errno beállítva */
static int map_fd(int64_t m) {
    pthread_mutex_lock(&map_zar);
    if (!map_fdk) {
        map_fdk = xmalloc(sizeof(int) * (size_t)(aur_bpf_mapszam ? aur_bpf_mapszam : 1));
        for (int64_t i = 0; i < aur_bpf_mapszam; i++) map_fdk[i] = -1;
    }
    int fd = map_fdk[m];
    if (fd < 0) {
        const bpf_map_leiro *l = &aur_bpf_mapok[m];
        bpf_attr a = {0};
        int gyuru = (l->jelzok & 16) != 0;
        put32(&a, 0, gyuru ? MAP_TYPE_RINGBUF : MAP_TYPE_HASH);
        put32(&a, 4, gyuru ? 0 : (uint32_t)l->kulcs_meret);
        put32(&a, 8, gyuru ? 0 : (uint32_t)l->ertek_meret);
        put32(&a, 12, (uint32_t)l->max);
        nev16((char *)a.b + 28, l->nev);
        fd = (int)bpf_hivas(MAP_CREATE, &a);
        if (fd >= 0) map_fdk[m] = fd;
    }
    int e = errno;
    pthread_mutex_unlock(&map_zar);
    errno = e;
    return fd;
}

static int map_fd_vagy_hiba(int64_t m, int64_t line) {
    int fd = map_fd(m);
    if (fd < 0) {
        char uz[512];
        int e = errno;
        snprintf(uz, sizeof uz, "a(z) '%s' BPF-map nem hozható létre: %s%s", aur_bpf_mapok[m].nev, strerror(e), jog_tipp(e));
        aur_fail(line, uz);
    }
    return fd;
}

/* kulcs / érték a map bájtsorrendjében (a gépé, kis végű), a map méretére csonkítva */
static void kodol(uint8_t *ki, int64_t v, int64_t meret) { memcpy(ki, &v, (size_t)meret); }

static int64_t dekodol(const uint8_t *be, int64_t meret, int elojeles) {
    uint64_t v = 0;
    memcpy(&v, be, (size_t)meret);
    if (elojeles && meret < 8) {
        uint64_t elojel = 1ull << (meret * 8 - 1);
        v = (v ^ elojel) - elojel;
    }
    return (int64_t)v;
}

/* m[k]: hiányzó kulcsnál 0 (a kernelbeli programban is így) */
int64_t aur_bpf_map_olvas(int64_t m, int64_t kulcs, int64_t line) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, line);
    uint8_t k[8], v[8] = {0};
    kodol(k, kulcs, l->kulcs_meret);
    bpf_attr a = {0};
    put32(&a, 0, (uint32_t)fd);
    put64(&a, 8, (uintptr_t)k);
    put64(&a, 16, (uintptr_t)v);
    if (bpf_hivas(MAP_LOOKUP_ELEM, &a) != 0) return 0;
    return dekodol(v, l->ertek_meret, (l->jelzok & 2) != 0);
}

int64_t aur_bpf_map_van(int64_t m, int64_t kulcs, int64_t line) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, line);
    uint8_t k[8], v[8];
    kodol(k, kulcs, l->kulcs_meret);
    bpf_attr a = {0};
    put32(&a, 0, (uint32_t)fd);
    put64(&a, 8, (uintptr_t)k);
    put64(&a, 16, (uintptr_t)v);
    return bpf_hivas(MAP_LOOKUP_ELEM, &a) == 0;
}

void aur_bpf_map_ir(int64_t m, int64_t kulcs, int64_t ertek, int64_t line) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, line);
    uint8_t k[8], v[8];
    kodol(k, kulcs, l->kulcs_meret);
    kodol(v, ertek, l->ertek_meret);
    bpf_attr a = {0};
    put32(&a, 0, (uint32_t)fd);
    put64(&a, 8, (uintptr_t)k);
    put64(&a, 16, (uintptr_t)v);
    if (bpf_hivas(MAP_UPDATE_ELEM, &a) != 0) {
        char uz[512];
        int e = errno;
        if (e == E2BIG)
            snprintf(uz, sizeof uz, "a(z) '%s' BPF-map megtelt (%lld elem fér bele)", l->nev, (long long)l->max);
        else
            snprintf(uz, sizeof uz, "a(z) '%s' BPF-map nem írható: %s%s", l->nev, strerror(e), jog_tipp(e));
        aur_fail(line, uz);
    }
}

void aur_bpf_map_torol(int64_t m, int64_t kulcs, int64_t line) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, line);
    uint8_t k[8];
    kodol(k, kulcs, l->kulcs_meret);
    bpf_attr a = {0};
    put32(&a, 0, (uint32_t)fd);
    put64(&a, 8, (uintptr_t)k);
    bpf_hivas(MAP_DELETE_ELEM, &a); /* a hiányzó kulcs nem hiba */
}

/* m.kulcsok(): a kulcsok listája (a bejárás közben változhat a map; ez egy pillanatkép) */
void *aur_bpf_map_kulcsok(int64_t m, int64_t line) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, line);
    const aur_type *t = (l->jelzok & 4) ? &aur_list_bool_type : (l->jelzok & 8) ? &aur_list_u64_type : &aur_list_int_type;
    void *lista = aur_list_new(t, 16);
    uint8_t elozo[8], kov[8];
    int elso = 1;
    for (int64_t n = 0; n <= l->max; n++) {
        bpf_attr a = {0};
        put32(&a, 0, (uint32_t)fd);
        put64(&a, 8, elso ? 0 : (uintptr_t)elozo);
        put64(&a, 16, (uintptr_t)kov);
        if (bpf_hivas(MAP_GET_NEXT_KEY, &a) != 0) break;
        aur_list_push(lista, dekodol(kov, l->kulcs_meret, (l->jelzok & 1) != 0));
        memcpy(elozo, kov, sizeof kov);
        elso = 0;
    }
    return lista;
}

/* ---- programok ---- */

static void *betolt_hiba(const char *fmt, const char *a, const char *b, const char *c) {
    char uz[1024];
    snprintf(uz, sizeof uz, fmt, a, b, c);
    return result_err_cstr(&aur_result_int_type, uz);
}

/* az ellenőrző naplójának vége (az utolsó n sor), behúzva */
static void naplo_vege(buf *ki, const char *naplo, int n) {
    const char *p = naplo + strlen(naplo);
    while (p > naplo && (p[-1] == '\n' || p[-1] == ' ')) p--;
    const char *veg = p;
    int sorok = 0;
    while (p > naplo && sorok < n) {
        p--;
        if (*p == '\n') sorok++;
    }
    if (*p == '\n') p++;
    while (p < veg) {
        const char *s = memchr(p, '\n', (size_t)(veg - p));
        const char *e = s ? s : veg;
        buf_add(ki, "\n    ", 5);
        for (const char *c = p; c < e; c++)
            if ((unsigned char)*c >= 0x20 || *c == '\t') buf_add(ki, c, 1);
        p = s ? s + 1 : veg;
    }
}

/* a tracepoint azonosítója a tracefs-ből (ha nincs csatolva, megpróbálja csatolni) */
static long tracepoint_id(const char *kat_nev) {
    static const char *helyek[] = {"/sys/kernel/tracing", "/sys/kernel/debug/tracing"};
    for (int probalkozas = 0; probalkozas < 2; probalkozas++) {
        for (size_t i = 0; i < sizeof helyek / sizeof *helyek; i++) {
            char ut[512];
            snprintf(ut, sizeof ut, "%s/events/%s/id", helyek[i], kat_nev);
            FILE *f = fopen(ut, "r");
            if (!f) continue;
            long id = -1;
            if (fscanf(f, "%ld", &id) != 1) id = -1;
            fclose(f);
            if (id >= 0) return id;
        }
        /* a tracefs nincs csatolva (pl. az Aurela Linux initje után): csatoljuk */
        if (mount("tracefs", "/sys/kernel/tracing", "tracefs", 0, NULL) != 0) break;
    }
    return -1;
}

/* ---- a futó kernel BTF-je (/sys/kernel/btf/vmlinux) ----
 * Az LSM-horog azonosítója (attach_btf_id) és a kernelstruktúrák mezőinek eltolása innen jön,
 * így a program a futó kernel elrendezéséhez igazodik (nem a fordítógépéhez). */

typedef struct {
    uint8_t *adat;
    size_t meret;
    uint32_t *helyek; /* típusazonosító → a leírás helye az adatban */
    uint32_t db;
    const char *str;
    uint32_t str_hossz;
} vmlinux_btf;

static vmlinux_btf *vbtf;

static uint32_t v32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static vmlinux_btf *vbtf_betolt(void) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if (vbtf) {
        pthread_mutex_unlock(&mu);
        return vbtf;
    }
    FILE *f = fopen("/sys/kernel/btf/vmlinux", "rb");
    if (!f) {
        pthread_mutex_unlock(&mu);
        return NULL;
    }
    size_t kap = 1 << 23, n = 0;
    uint8_t *adat = xmalloc(kap);
    for (size_t k; (k = fread(adat + n, 1, kap - n, f)) > 0;) {
        n += k;
        if (n == kap) {
            kap *= 2;
            adat = realloc(adat, kap);
            if (!adat) aur_fail(0, "elfogyott a memória");
        }
    }
    fclose(f);
    if (n < 24 || (adat[0] | adat[1] << 8) != 0xEB9F) {
        free(adat);
        pthread_mutex_unlock(&mu);
        return NULL;
    }
    uint32_t hdr = v32(adat + 4), toff = v32(adat + 8), tlen = v32(adat + 12), soff = v32(adat + 16), slen = v32(adat + 20);
    vmlinux_btf *b = xmalloc(sizeof *b);
    b->adat = adat;
    b->meret = n;
    b->str = (const char *)adat + hdr + soff;
    b->str_hossz = slen;
    size_t hkap = 1 << 17;
    b->helyek = xmalloc(sizeof(uint32_t) * hkap);
    b->db = 1; /* a 0. típus a void */
    b->helyek[0] = 0;
    for (uint32_t p = hdr + toff; p + 12 <= hdr + toff + tlen;) {
        uint32_t info = v32(adat + p + 4);
        uint32_t fajta = (info >> 24) & 0x1f, vlen = info & 0xffff;
        uint32_t extra = 0;
        switch (fajta) {
        case 1: case 14: case 17: extra = 4; break;   /* INT, VAR, DECL_TAG */
        case 3: extra = 12; break;                     /* ARRAY */
        case 4: case 5: case 15: case 19: extra = vlen * 12; break; /* STRUCT, UNION, DATASEC, ENUM64 */
        case 6: case 13: extra = vlen * 8; break;      /* ENUM, FUNC_PROTO */
        default: extra = 0;
        }
        if (b->db == hkap) {
            hkap *= 2;
            b->helyek = realloc(b->helyek, sizeof(uint32_t) * hkap);
            if (!b->helyek) aur_fail(0, "elfogyott a memória");
        }
        b->helyek[b->db++] = p;
        p += 12 + extra;
    }
    vbtf = b;
    pthread_mutex_unlock(&mu);
    return b;
}

static const char *vbtf_nev(vmlinux_btf *b, uint32_t off) { return off < b->str_hossz ? b->str + off : ""; }

/* a megadott nevű és fajtájú típus azonosítója (0, ha nincs) */
static uint32_t vbtf_keres(vmlinux_btf *b, const char *nev, uint32_t fajta) {
    for (uint32_t id = 1; id < b->db; id++) {
        const uint8_t *t = b->adat + b->helyek[id];
        if (((v32(t + 4) >> 24) & 0x1f) == fajta && strcmp(vbtf_nev(b, v32(t)), nev) == 0) return id;
    }
    return 0;
}

/* a mező bájteltolása a struktúrában (a névtelen beágyazott struktúrákban / uniókban is keres) */
static int64_t vbtf_mezo_id(vmlinux_btf *b, uint32_t id, const char *mezo, int melyseg) {
    if (id == 0 || id >= b->db || melyseg > 8) return -1;
    const uint8_t *t = b->adat + b->helyek[id];
    uint32_t info = v32(t + 4), fajta = (info >> 24) & 0x1f, vlen = info & 0xffff, kf = info >> 31;
    if (fajta != 4 && fajta != 5) return -1;
    for (uint32_t i = 0; i < vlen; i++) {
        const uint8_t *m = t + 12 + i * 12;
        uint32_t nev = v32(m), tip = v32(m + 4), off = v32(m + 8);
        uint32_t bitek = kf ? (off & 0xffffff) : off;
        if (nev == 0) {
            int64_t belso = vbtf_mezo_id(b, tip, mezo, melyseg + 1);
            if (belso >= 0) return bitek / 8 + belso;
        } else if (strcmp(vbtf_nev(b, nev), mezo) == 0) {
            return bitek / 8;
        }
    }
    return -1;
}

static int64_t vbtf_mezo(vmlinux_btf *b, const char *strukt_mezo) {
    char strukt[128];
    const char *pont = strchr(strukt_mezo, '.');
    if (!pont || (size_t)(pont - strukt_mezo) >= sizeof strukt) return -1;
    memcpy(strukt, strukt_mezo, (size_t)(pont - strukt_mezo));
    strukt[pont - strukt_mezo] = 0;
    return vbtf_mezo_id(b, vbtf_keres(b, strukt, 4), pont + 1, 0);
}

/* a programok BTF-je (típusok és a sorok szövege), egyszer betöltve; -1, ha nincs vagy a kernel
 * nem fogadja el (ilyenkor a programok sorinformáció nélkül töltődnek be) */
static int btf_fd(void) {
    static int fd = -2;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if (fd == -2) {
        fd = -1;
        if (aur_bpf_btf_meret > 0) {
            static char btf_naplo[65536];
            bpf_attr a = {0};
            put64(&a, 0, (uintptr_t)aur_bpf_btf);
            put32(&a, 16, (uint32_t)aur_bpf_btf_meret);
            if (getenv("AURELA_BPF_NAPLO")) {
                put64(&a, 8, (uintptr_t)btf_naplo);
                put32(&a, 20, sizeof btf_naplo);
                put32(&a, 24, 1);
            }
            fd = (int)bpf_hivas(BTF_LOAD, &a);
            if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
            else {
                if (getenv("AURELA_BPF_NAPLO")) fprintf(stderr, "bpf: a BTF nem tölthető be (%s):\n%s\n", strerror(errno), btf_naplo);
                fd = -1;
            }
        }
    }
    pthread_mutex_unlock(&mu);
    return fd;
}

/* egy betöltési kísérlet; btf < 0: sorinformáció nélkül; naplo != NULL: az ellenőrző naplójával */
static __thread uint32_t aktualis_horog; /* LSM: a horog BTF-azonosítója (attach_btf_id) */

static int prog_betolt(const bpf_prog_leiro *pr, const uint8_t *kod, uint32_t tipus, uint32_t csatolas, int btf,
                       char *naplo, size_t nmeret) {
    bpf_attr a = {0};
    put32(&a, 0, tipus);
    put32(&a, 4, (uint32_t)pr->utasitasok);
    put64(&a, 8, (uintptr_t)kod);
    put64(&a, 16, (uintptr_t) "GPL");
    if (naplo) {
        put32(&a, 24, 1);
        put32(&a, 28, (uint32_t)nmeret);
        put64(&a, 32, (uintptr_t)naplo);
    }
    nev16((char *)a.b + 48, pr->nev);
    put32(&a, 68, csatolas);
    if (aktualis_horog) put32(&a, 108, aktualis_horog);
    if (btf >= 0 && pr->func_info_db > 0) {
        put32(&a, 72, (uint32_t)btf);
        put32(&a, 76, 8);
        put64(&a, 80, (uintptr_t)pr->func_info);
        put32(&a, 88, (uint32_t)pr->func_info_db);
        if (pr->line_info_db > 0) {
            put32(&a, 92, 16);
            put64(&a, 96, (uintptr_t)pr->line_info);
            put32(&a, 104, (uint32_t)pr->line_info_db);
        }
    }
    return (int)bpf_hivas(PROG_LOAD, &a);
}

/* az ellenőrző naplójából: az utolsó Aurela-sor ("; forrás @ fájl:sor") és az ok (az utolsó
 * érdemi sor a "processed …" statisztika előtt) */
static void naplo_forditas(buf *ki, const char *naplo) {
    const char *forras = NULL, *forras_veg = NULL, *ok = NULL, *ok_veg = NULL;
    for (const char *p = naplo; *p;) {
        const char *v = strchr(p, '\n');
        const char *e = v ? v : p + strlen(p);
        if (e - p > 2 && p[0] == ';' && p[1] == ' ' && memmem(p, (size_t)(e - p), " @ ", 3)) {
            forras = p + 2;
            forras_veg = e;
        } else if (e > p && strncmp(p, "processed ", 10) != 0 && strncmp(p, "verification time", 17) != 0) {
            ok = p;
            ok_veg = e;
        }
        p = v ? v + 1 : e;
    }
    if (forras) {
        /* "kód @ fájl:sor" → "fájl:sor: kód" */
        const char *kukac = NULL;
        for (const char *q = forras; q + 3 <= forras_veg; q++)
            if (memcmp(q, " @ ", 3) == 0) kukac = q;
        buf_add(ki, "\n  ", 3);
        buf_add(ki, kukac + 3, forras_veg - kukac - 3);
        buf_add(ki, ": ", 2);
        const char *k = forras;
        while (k < kukac && (*k == ' ' || *k == '\t')) k++;
        buf_add(ki, k, kukac - k);
    }
    if (ok) {
        while (ok < ok_veg && ((unsigned char)*ok < 0x20 || *ok == ' ')) ok++;
        buf_add(ki, "\n  ok: ", 8);
        buf_add(ki, ok, ok_veg - ok);
    }
}

/* Egy program betöltése: az utasítások másolata a map-, mező- és kfunc-hivatkozások helyén a futó
 * kernel értékeivel, majd PROG_LOAD (elutasításnál az ellenőrző naplójával, Aurela-sorral).
 * A program fájlleírója, vagy -1 (a hibaérték a *hiba-ban). */
static int prog_kesz(const bpf_prog_leiro *pr, uint32_t tipus, uint32_t csatolas, uint32_t horog_id, void **hiba) {
    /* az utasítások másolata, a map-hivatkozások helyén a map fájlleírójával */
    size_t meret = (size_t)pr->utasitasok * 8;
    uint8_t *kod = xmalloc(meret ? meret : 8);
    memcpy(kod, pr->kod, meret);
    for (int64_t r = 0; r < pr->relszam; r++) {
        int64_t u = pr->rel[2 * r], m = pr->rel[2 * r + 1];
        uint8_t *ins = kod + u * 8;
        if (((uint64_t)m & MEZO_JEL) && strncmp(aur_bpf_mezok[m & ~(int64_t)MEZO_JEL], "kfunc:", 6) == 0) {
            /* kernelfüggvény hívása: BPF_PSEUDO_KFUNC_CALL a futó kernel BTF-azonosítójával */
            const char *fnev = aur_bpf_mezok[m & ~(int64_t)MEZO_JEL] + 6;
            vmlinux_btf *vb = vbtf_betolt();
            uint32_t id = vb ? vbtf_keres(vb, fnev, 12 /* FUNC */) : 0;
            if (!id) {
                free(kod);
                { *hiba = betolt_hiba("a futó kernelben nincs '%s' kernelfüggvény (kfunc)%s%s", fnev, "", ""); return -1; }
            }
            ins[1] = (uint8_t)((ins[1] & 0x0f) | (2 << 4)); /* src_reg = BPF_PSEUDO_KFUNC_CALL */
            memset(ins + 2, 0, 2);                         /* off = 0: a vmlinux BTF-je */
            int32_t imm = (int32_t)id;
            memcpy(ins + 4, &imm, 4);
            continue;
        }
        if ((uint64_t)m & MEZO_JEL) {
            /* kernelstruktúra mezőjének eltolása a futó kernel BTF-jéből: sima 64 bites állandó */
            const char *mezo = aur_bpf_mezok[m & ~(int64_t)MEZO_JEL];
            vmlinux_btf *vb = vbtf_betolt();
            int64_t off = vb ? vbtf_mezo(vb, mezo) : -1;
            if (off < 0) {
                free(kod);
                { *hiba = betolt_hiba("a futó kernel BTF-jében nincs '%s' mező (/sys/kernel/btf/vmlinux)%s%s", mezo, "", ""); return -1; }
            }
            int32_t lo = (int32_t)off;
            memcpy(ins + 4, &lo, 4);
            memset(ins + 12, 0, 4);
            continue;
        }
        int fd = map_fd(m);
        if (fd < 0) {
            int e = errno;
            free(kod);
            { *hiba = betolt_hiba("a(z) '%s' BPF-map nem hozható létre: %s%s", aur_bpf_mapok[m].nev, strerror(e), jog_tipp(e)); return -1; }
        }
        ins[1] = (uint8_t)((ins[1] & 0x0f) | (1 << 4)); /* src_reg = BPF_PSEUDO_MAP_FD */
        int32_t imm = fd;
        memcpy(ins + 4, &imm, 4);
        memset(ins + 12, 0, 4); /* a cím felső fele (a következő utasítás imm mezője) */
    }

    aktualis_horog = horog_id;
    int btf = btf_fd();
    int pfd = prog_betolt(pr, kod, tipus, csatolas, btf, NULL, 0);
    if (pfd < 0) {
        int e = errno;
        if (e == EPERM) {
            free(kod);
            { *hiba = betolt_hiba("a(z) '%s' BPF-program nem tölthető be: %s%s", pr->nev, strerror(e), jog_tipp(e)); return -1; }
        }
        /* újra, az ellenőrző naplójával (a sorinformációval a napló az Aurela-sorokat is mutatja) */
        size_t nmeret = 1 << 20;
        char *naplo = calloc(1, nmeret);
        pfd = naplo ? prog_betolt(pr, kod, tipus, csatolas, btf, naplo, nmeret) : -1;
        if (pfd < 0 && btf >= 0) {
            /* ha a kernel a sorinformációt nem fogadja el, nélküle is megpróbáljuk */
            char *naplo2 = calloc(1, nmeret);
            pfd = naplo2 ? prog_betolt(pr, kod, tipus, csatolas, -1, naplo2, nmeret) : -1;
            if (pfd < 0 && naplo2 && naplo && !strstr(naplo, "\n; ") && naplo[0] != ';') {
                free(naplo);
                naplo = naplo2;
            } else {
                free(naplo2);
            }
        }
        if (getenv("AURELA_BPF_NAPLO") && naplo) fprintf(stderr, "bpf: az ellenőrző naplója (btf=%d):\n%s\n", btf, naplo);
        if (pfd < 0) {
            buf b = {0};
            char fej[512];
            snprintf(fej, sizeof fej, "a(z) '%s' BPF-programot a kernel ellenőrzője elutasította (%s):", pr->nev, strerror(e));
            buf_add(&b, fej, (int64_t)strlen(fej));
            if (naplo) {
                naplo_forditas(&b, naplo);
                buf_add(&b, "\n  a napló vége:", 17);
                naplo_vege(&b, naplo, 12);
            }
            free(naplo);
            free(kod);
            *hiba = aur_result_err(&aur_result_int_type, buf_to_str(&b)); return -1;
        }
        free(naplo);
    }
    free(kod);

    return pfd;
}

/* ---- sched_ext (kísérleti): a program sched_ext-visszahívásaiból egy ütemező ----
 * A struct_ops térkép értéke a futó kernel `struct bpf_struct_ops_sched_ext_ops` szerkezete: a
 * `data` (struct sched_ext_ops) tagjaiban a visszahívások programjainak fájlleírói, a `name`-ben
 * az ütemező neve. A programok PROG_TYPE_STRUCT_OPS típusúak, a csatolásuk a tag sorszáma, a
 * horog a `sched_ext_ops` BTF-azonosítója. A link tartja az ütemezőt; a lezárása kikapcsolja. */

/* a struktúra közvetlen tagjának sorszáma és bájteltolása (a tag neve szerint); -1, ha nincs */
static int vbtf_tag(vmlinux_btf *b, uint32_t id, const char *nev, int64_t *eltolas) {
    if (id == 0 || id >= b->db) return -1;
    const uint8_t *t = b->adat + b->helyek[id];
    uint32_t info = v32(t + 4), vlen = info & 0xffff, kf = info >> 31;
    for (uint32_t i = 0; i < vlen; i++) {
        const uint8_t *m = t + 12 + i * 12;
        if (strcmp(vbtf_nev(b, v32(m)), nev) == 0) {
            uint32_t off = v32(m + 8);
            *eltolas = (kf ? (off & 0xffffff) : off) / 8;
            return (int)i;
        }
    }
    return -1;
}

static void *utemezo_betolt(int64_t line) {
    (void)line;
    vmlinux_btf *vb = vbtf_betolt();
    uint32_t ops_id = vb ? vbtf_keres(vb, "sched_ext_ops", 4) : 0;
    uint32_t ertek_id = vb ? vbtf_keres(vb, "bpf_struct_ops_sched_ext_ops", 4) : 0;
    if (!ops_id || !ertek_id)
        return betolt_hiba("a futó kernel nem támogatja a sched_ext-et (CONFIG_SCHED_CLASS_EXT; BTF: %s)%s%s",
                           vb ? "megvan" : "nincs /sys/kernel/btf/vmlinux", "", "");
    uint32_t meret = v32(vb->adat + vb->helyek[ertek_id] + 8);
    int64_t data_off = 0, nev_off = 0;
    if (vbtf_tag(vb, ertek_id, "data", &data_off) < 0 || vbtf_tag(vb, ops_id, "name", &nev_off) < 0)
        return betolt_hiba("a futó kernel sched_ext_ops szerkezete ismeretlen%s%s%s", "", "", "");
    uint8_t *ertek = calloc(1, meret);
    int fdk[64], db = 0;
    void *hiba = NULL;
    for (int64_t q = 0; q < aur_bpf_programszam && db < 64; q++) {
        const bpf_prog_leiro *pr = &aur_bpf_programok[q];
        if (strncmp(pr->tipus, "sched_ext/", 10) != 0) continue;
        int64_t tag_off = 0;
        int tag = vbtf_tag(vb, ops_id, pr->tipus + 10, &tag_off);
        if (tag < 0) {
            hiba = betolt_hiba("a futó kernel sched_ext_ops szerkezetében nincs '%s' visszahívás%s%s", pr->tipus + 10, "", "");
            break;
        }
        int pfd = prog_kesz(pr, PROG_TYPE_STRUCT_OPS, (uint32_t)tag, ops_id, &hiba);
        if (pfd < 0) break;
        fdk[db++] = pfd;
        uint64_t v = (uint64_t)pfd;
        memcpy(ertek + data_off + tag_off, &v, 8);
    }
    int map = -1, link = -1;
    int btf = btf_fd();
    if (!hiba && btf < 0)
        hiba = betolt_hiba("az ütemezőhöz a program BTF-je kell, de a kernel nem fogadta el%s%s%s", "", "", "");
    if (!hiba) {
        snprintf((char *)ertek + data_off + nev_off, 64, "aurela");
        bpf_attr a = {0};
        put32(&a, 0, MAP_TYPE_STRUCT_OPS);
        put32(&a, 4, 4);
        put32(&a, 8, meret);
        put32(&a, 12, 1);
        put32(&a, 16, MAP_F_LINK);
        nev16((char *)a.b + 28, "aurela_utemezo");
        /* a kernel struct_ops térképhez is a program (felhasználói) BTF-jét kéri */
        put32(&a, 48, (uint32_t)btf);
        put32(&a, 60, ertek_id);
        map = (int)bpf_hivas(MAP_CREATE, &a);
        if (map < 0) {
            int e = errno;
            hiba = betolt_hiba("az ütemező (struct_ops) nem hozható létre: %s%s%s", strerror(e), jog_tipp(e), "");
        }
    }
    if (!hiba) {
        uint32_t kulcs = 0;
        bpf_attr a = {0};
        put32(&a, 0, (uint32_t)map);
        put64(&a, 8, (uintptr_t)&kulcs);
        put64(&a, 16, (uintptr_t)ertek);
        if (bpf_hivas(MAP_UPDATE_ELEM, &a) != 0) {
            int e = errno;
            hiba = betolt_hiba("az ütemező visszahívásai nem regisztrálhatók: %s%s%s", strerror(e), jog_tipp(e), "");
        }
    }
    if (!hiba) {
        bpf_attr l = {0};
        put32(&l, 0, (uint32_t)map);
        put32(&l, 8, ATTACH_STRUCT_OPS);
        link = (int)bpf_hivas(LINK_CREATE, &l);
        if (link < 0) {
            int e = errno;
            hiba = betolt_hiba("az ütemező nem kapcsolható be: %s%s%s", strerror(e),
                               e == EBUSY || e == EEXIST ? " (már fut egy sched_ext-ütemező)" : jog_tipp(e), "");
        }
    }
    /* a link tartja a térképet, a térkép a programokat */
    for (int i = 0; i < db; i++) close(fdk[i]);
    if (map >= 0) close(map);
    free(ertek);
    if (hiba) return hiba;
    fcntl(link, F_SETFD, FD_CLOEXEC);
    return aur_result_ok(&aur_result_int_type, link);
}

/* bpf.betolt(program, felület): betöltés a kernelbe (az ellenőrzővel) és csatolás;
 * az eredmény egy leíró, amíg nyitva van (vagy a program fut), a program csatolva marad */
void *aur_bpf_betolt(int64_t p, aur_str *felulet, int64_t line) {
    if (p < 0 || p >= aur_bpf_programszam) aur_fail(line, "ismeretlen BPF-program");
    const bpf_prog_leiro *pr = &aur_bpf_programok[p];
    if (strncmp(pr->tipus, "sched_ext/", 10) == 0) return utemezo_betolt(line);
    int xdp = strcmp(pr->tipus, "xdp") == 0;
    int lsm = strncmp(pr->tipus, "lsm/", 4) == 0;
    uint32_t horog_id = 0;
    if (lsm) {
        char fnev[160];
        snprintf(fnev, sizeof fnev, "bpf_lsm_%s", pr->tipus + 4);
        vmlinux_btf *vb = vbtf_betolt();
        horog_id = vb ? vbtf_keres(vb, fnev, 12 /* FUNC */) : 0;
        if (!horog_id)
            return betolt_hiba("a futó kernelben nincs '%s' LSM-horog (BTF: %s; CONFIG_BPF_LSM és a bpf az lsm= listában kell)",
                               pr->tipus + 4, vb ? "megvan" : "nincs /sys/kernel/btf/vmlinux", "");
    }
    unsigned ifindex = 0;
    if (xdp) {
        ifindex = if_nametoindex(felulet->data);
        if (!ifindex) return betolt_hiba("nincs '%s' nevű hálózati felület%s%s", felulet->data, "", "");
    }

    void *hiba = NULL;
    uint32_t tipus = xdp ? PROG_TYPE_XDP : lsm ? PROG_TYPE_LSM : PROG_TYPE_TRACEPOINT;
    uint32_t csatolas = xdp ? ATTACH_XDP : lsm ? ATTACH_LSM_MAC : 0;
    int pfd = prog_kesz(pr, tipus, csatolas, horog_id, &hiba);
    if (pfd < 0) return hiba;

    int leiro;
    if (xdp) {
        bpf_attr l = {0};
        put32(&l, 0, (uint32_t)pfd);
        put32(&l, 4, ifindex);
        put32(&l, 8, ATTACH_XDP);
        leiro = (int)bpf_hivas(LINK_CREATE, &l);
        if (leiro < 0) {
            int e = errno;
            close(pfd);
            return betolt_hiba("a BPF-program nem csatolható a(z) '%s' felületre: %s%s", felulet->data, strerror(e), jog_tipp(e));
        }
    } else if (lsm) {
        /* az LSM-program csatolása (megfigyelő mód: a program mindig engedélyez) */
        bpf_attr l = {0};
        put64(&l, 0, 0);
        put32(&l, 8, (uint32_t)pfd);
        leiro = (int)bpf_hivas(RAW_TRACEPOINT_OPEN, &l);
        if (leiro < 0) {
            int e = errno;
            close(pfd);
            return betolt_hiba("a BPF-program nem csatolható a(z) '%s' LSM-horogra: %s%s", pr->tipus + 4, strerror(e), jog_tipp(e));
        }
    } else {
        const char *kat_nev = pr->tipus + strlen("tracepoint/");
        long id = tracepoint_id(kat_nev);
        if (id < 0) {
            close(pfd);
            return betolt_hiba("nincs '%s' nyomkövetési pont (tracefs: /sys/kernel/tracing/events/%s)%s", kat_nev, kat_nev, "");
        }
        /* struct perf_event_attr: type, size, config, sample_period, …, wakeup_events (48) */
        uint8_t attr[128] = {0};
        uint32_t tipus = 2 /* PERF_TYPE_TRACEPOINT */, hossz = sizeof attr, egy32 = 1;
        uint64_t config = (uint64_t)id, egy = 1;
        memcpy(attr, &tipus, 4);
        memcpy(attr + 4, &hossz, 4);
        memcpy(attr + 8, &config, 8);
        memcpy(attr + 16, &egy, 8);
        memcpy(attr + 48, &egy32, 4);
        leiro = (int)syscall(SYS_perf_event_open, attr, -1, 0, -1, 8 /* PERF_FLAG_FD_CLOEXEC */);
        if (leiro < 0 || ioctl(leiro, 0x40042408 /* PERF_EVENT_IOC_SET_BPF */, pfd) != 0 ||
            ioctl(leiro, 0x2400 /* PERF_EVENT_IOC_ENABLE */, 0) != 0) {
            int e = errno;
            if (leiro >= 0) close(leiro);
            close(pfd);
            return betolt_hiba("a BPF-program nem csatolható a(z) '%s' nyomkövetési pontra: %s%s", kat_nev, strerror(e),
                               jog_tipp(e));
        }
    }
    /* a csatolás (link / perf esemény) tartja a programot */
    close(pfd);
    fcntl(leiro, F_SETFD, FD_CLOEXEC);
    return aur_result_ok(&aur_result_int_type, leiro);
}

/* bpf.levalaszt(leíró): a program leválasztása (a kernel eltávolítja, ha más nem tartja) */
void aur_bpf_levalaszt(int64_t h) {
    if (h >= 0) close((int)h);
}

/* ---- gyűrűpuffer (RINGBUF) olvasása a vezérlőben ----
 * A fogyasztói lap írható, a termelői lap és az adatterület (kétszer leképezve) csak olvasható.
 * Egy rekord: 8 bájtos fejléc (hossz, foglalt / eldobott jelző), utána az adat, 8-ra kerekítve. */

typedef struct {
    uint64_t *fogyaszto;
    const uint64_t *termelo;
    const uint8_t *adat;
    uint64_t maszk;
} gyuru_allapot;

static gyuru_allapot *gyuruk;
static pthread_mutex_t gyuru_mu = PTHREAD_MUTEX_INITIALIZER;

/* gyuru.fogad(ms): a következő rekord bájtjai; ms < 0: vár, amíg jön; időtúllépéskor hiba */
void *aur_bpf_gyuru_fogad(int64_t m, int64_t ms) {
    const bpf_map_leiro *l = &aur_bpf_mapok[m];
    int fd = map_fd_vagy_hiba(m, 0);
    pthread_mutex_lock(&gyuru_mu);
    if (!gyuruk) gyuruk = calloc((size_t)(aur_bpf_mapszam ? aur_bpf_mapszam : 1), sizeof(gyuru_allapot));
    gyuru_allapot *g = &gyuruk[m];
    if (!g->fogyaszto) {
        long lap = sysconf(_SC_PAGESIZE);
        void *f = mmap(NULL, (size_t)lap, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        void *t = mmap(NULL, (size_t)lap + 2 * (size_t)l->max, PROT_READ, MAP_SHARED, fd, lap);
        if (f == MAP_FAILED || t == MAP_FAILED) {
            pthread_mutex_unlock(&gyuru_mu);
            char uz[300];
            snprintf(uz, sizeof uz, "a(z) '%s' gyűrűpuffer nem képezhető le: %s", l->nev, strerror(errno));
            return result_err_cstr(&aur_result_obj_type, uz);
        }
        g->fogyaszto = f;
        g->termelo = t;
        g->adat = (const uint8_t *)t + lap;
        g->maszk = (uint64_t)l->max - 1;
    }
    pthread_mutex_unlock(&gyuru_mu);
    int64_t hatarido = ms >= 0 ? aur_ido_most() + ms : -1;
    for (;;) {
        uint64_t cons = __atomic_load_n(g->fogyaszto, __ATOMIC_ACQUIRE);
        uint64_t prod = __atomic_load_n(g->termelo, __ATOMIC_ACQUIRE);
        while (cons < prod) {
            const uint8_t *fej = g->adat + (cons & g->maszk);
            uint32_t hossz = __atomic_load_n((const uint32_t *)fej, __ATOMIC_ACQUIRE);
            if (hossz & (1u << 31)) break; /* még írja a kernel */
            uint32_t meret = hossz & ~(3u << 30);
            uint64_t kov = cons + ((meret + 8 + 7) & ~7u);
            if (!(hossz & (1u << 30))) {
                aur_bajtok *b = aur_bajtok_uj();
                aur_bajtok_hozzaad(b, fej + 8, meret);
                __atomic_store_n(g->fogyaszto, kov, __ATOMIC_RELEASE);
                return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)b);
            }
            __atomic_store_n(g->fogyaszto, kov, __ATOMIC_RELEASE);
            cons = kov;
        }
        int64_t hatra = hatarido < 0 ? -1 : hatarido - aur_ido_most();
        if (hatarido >= 0 && hatra <= 0) return result_err_cstr(&aur_result_obj_type, "nem jött esemény (időtúllépés)");
        struct pollfd p = {fd, POLLIN, 0};
        aur_blokkol_kezd();
        poll(&p, 1, hatra < 0 ? 1000 : (int)(hatra < 1000 ? hatra : 1000));
        aur_blokkol_vege();
    }
}
