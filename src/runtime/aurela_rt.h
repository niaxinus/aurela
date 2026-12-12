/*
 * Az Aurela futtatókörnyezetének belső fejléce: a rétegek közös típusai és függvényei.
 *
 * Rétegek (mindegyik csak a fölötte állókra épül):
 *   mag.c    ARC, copy-on-write, string, lista, szótár, T! értékek, kiírás, futásidejű hibák
 *   async.c  feladatok és ütemező (lusta szálkészlet), időzítők, a program belépési pontja
 *   io.c     fájlok, szabványos bemenet, külső programok, parancssor
 *   gpu.c    gpu.map / gpu.reduce OpenCL-lel, CPU-s visszaeséssel
 *   memoria.c nyers memória az unsafe module-ok C-hívásaihoz
 *
 * A fordító csak azokat a rétegeket fordítja a programba, amelyeket a generált kód használ.
 * A BELSO jelölésű nevek a rétegek között láthatók, a kész binárisból kifelé nem.
 */
#ifndef AURELA_RT_H
#define AURELA_RT_H

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <unistd.h>
#include <wctype.h>
#include <dirent.h>
#include <setjmp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>


#define BELSO __attribute__((visibility("hidden")))

/* AUR_ATOM (3.5): a stringével azonos elrendezésű, halhatatlan (rc = -1) objektum – a neve az értéke */
enum { AUR_STRING = 0, AUR_RECORD = 1, AUR_LIST = 2, AUR_CLOSURE = 3, AUR_TASK = 4, AUR_RESULT = 5, AUR_MAP = 6, AUR_BAJTOK = 7, AUR_ENUM = 8, AUR_ATOM = 9 };
/* értékfajták a típusleírókban; az f32 és az u64 csak a kiírásban, a rendezésben és az
 * egyenlőségben tér el a floattól és az inttől (a tárolás mindig 64 bites) */
enum { K_INT = 0, K_FLOAT = 1, K_BOOL = 2, K_OBJ = 3, K_F32 = 4, K_U64 = 5,
       /* csak lista elemfajtájaként (3.6): „lapos” rekord (csupa szám / bool mező) érték szerint a
        * lista adatában – a listatípus field_names mezője ilyenkor az elem rekordtípusa */
       K_INLINE = 6 };

typedef struct aur_type {
    int64_t kind;
    const char *name;
    int64_t nfields;                 /* rekord: mezők száma; lista: 1 */
    const char *const *field_names;  /* rekord: mezőnevek */
    const int64_t *field_kinds;      /* rekord: mezőnként; lista: [0] = elemtípus */
} aur_type;

typedef struct aur_obj {
    int64_t rc;
    const aur_type *type;
} aur_obj;

typedef struct aur_str {
    aur_obj h;
    int64_t len;
    char data[];
} aur_str;

/* Lista: az elemek 8 bájtos minták (int, float, mutató), két kivétellel (3.6):
 * - bool lista: az adat bájttömb (elemenként 0 / 1);
 * - lapos rekord lista (K_INLINE): minden elem egy teljes rekordobjektum (fejléc + mezők) a lista
 *   adatában, így az elemre mutató pointer érvényes rekord. A fejléc rc-je mindig 1 (a lista
 *   egyedi tulajdona); ilyen pointer csak kölcsönként vagy helyben módosító hívásban élhet, aki
 *   értékként viszi el az elemet, másolatot kap (aur_lista_kimasol).
 * Az általános kód az aur_le / aur_le_ir / aur_elemmeret segédekkel éri el az elemeket; a `data`
 * mezőt közvetlenül csak a fajtát ismerő kód használja. */
typedef struct aur_list {
    aur_obj h;
    int64_t len;
    int64_t cap;
    int64_t *data;
} aur_list;

/* bájtsor: elemenként egy bájt; a hossz a lista hosszával azonos helyen (16. bájt) */
typedef struct aur_bajtok {
    aur_obj h;
    int64_t len;
    int64_t cap;
    uint8_t *data;
} aur_bajtok;

typedef struct aur_record {
    aur_obj h;
    int64_t fields[];
} aur_record;

/* ---- listaelemek fajtafüggetlen elérése (lásd az aur_list leírását) ---- */
static inline int aur_bool_lista(const aur_list *l) { return l->h.type->field_kinds[0] == K_BOOL; }
static inline int aur_inline_lista(const aur_list *l) { return l->h.type->field_kinds[0] == K_INLINE; }
/* az inline lista elemének rekordtípusa (a listatípus field_names mezőjében) */
static inline const aur_type *aur_inline_tipus(const aur_type *t) { return (const aur_type *)(const void *)t->field_names; }
static inline int64_t aur_elemmeret_tipus(const aur_type *t) {
    int64_t k = t->field_kinds[0];
    return k == K_BOOL ? 1 : k == K_INLINE ? (int64_t)sizeof(aur_obj) + aur_inline_tipus(t)->nfields * 8 : 8;
}
static inline int64_t aur_elemmeret(const aur_list *l) { return aur_elemmeret_tipus(l->h.type); }
/* az i. elem 64 bites mintaként; inline listánál az elemre mutató (kölcsönzött) pointer */
static inline int64_t aur_le(const aur_list *l, int64_t i) {
    int64_t k = l->h.type->field_kinds[0];
    if (k == K_BOOL) return (int64_t)((const uint8_t *)l->data)[i];
    if (k == K_INLINE) return (int64_t)(intptr_t)((char *)l->data + i * aur_elemmeret(l));
    return l->data[i];
}
/* az i. elem írása; inline listánál a v rekord mezőinek bemásolása (a v-t nem engedi el) */
static inline void aur_le_ir(aur_list *l, int64_t i, int64_t v) {
    int64_t k = l->h.type->field_kinds[0];
    if (k == K_BOOL) {
        ((uint8_t *)l->data)[i] = (uint8_t)(v != 0);
    } else if (k == K_INLINE) {
        const aur_type *rt = aur_inline_tipus(l->h.type);
        aur_record *cel = (aur_record *)((char *)l->data + i * aur_elemmeret(l));
        cel->h.rc = 1;
        cel->h.type = rt;
        if ((intptr_t)v != (intptr_t)cel)
            __builtin_memcpy(cel->fields, ((aur_record *)(intptr_t)v)->fields, (size_t)rt->nfields * 8);
    } else {
        l->data[i] = v;
    }
}

typedef struct map_entry {
    int64_t key, val;
    uint64_t hash;
    int64_t alive;
} map_entry;

typedef struct aur_map {
    aur_obj h;
    int64_t len;        /* élő bejegyzések (a lista hosszával azonos helyen: 16. bájt) */
    int64_t cap;        /* entries kapacitása */
    int64_t n;          /* használt bejegyzések, a törölteket is beleértve */
    map_entry *entries; /* beszúrási sorrendben */
    int64_t *index;     /* nyílt címzés: bejegyzés sorszáma + 1, vagy 0 (üres) */
    int64_t icap;       /* 2 hatványa */
} aur_map;

/* Kontextusváltás a feladatok (stackful coroutine-ok) között. A glibc-ben erre a ucontext való;
 * a musl libc-ben nincs makecontext / swapcontext, ezért a statikus (musl) fordítás saját,
 * néhány utasításos váltót használ (AUR_SAJAT_KONTEXTUS). */
#if defined(AUR_SAJAT_KONTEXTUS) || !defined(__GLIBC__)
#  if !defined(__x86_64__)
#    error "a saját kontextusváltás egyelőre csak x86-64-re készült el"
#  endif
typedef struct aur_ctx {
    void *sp; /* a felfüggesztett verem teteje: ott vannak a mentett regiszterek */
} aur_ctx;
BELSO void aur_ctx_swap(aur_ctx *from, aur_ctx *to);
BELSO void aur_ctx_make(aur_ctx *c, void *stack, size_t size, void (*entry)(void));
#else
#  include <ucontext.h>
typedef ucontext_t aur_ctx;
#  define aur_ctx_swap(from, to) swapcontext((from), (to))
static inline void aur_ctx_make(aur_ctx *c, void *stack, size_t size, void (*entry)(void)) {
    getcontext(c);
    c->uc_stack.ss_sp = stack;
    c->uc_stack.ss_size = size;
    c->uc_link = NULL;
    makecontext(c, entry, 0);
}
#endif

typedef struct aur_task aur_task;
typedef int64_t (*task_body)(aur_task *);

struct aur_task {
    aur_obj h;
    int64_t result;      /* az eredmény 64 bites mintája */
    int64_t result_kind; /* K_*: objektum eredményt a feladat megszűnésekor el kell engedni */
    task_body body;      /* NULL: nincs saját kódja (pl. időzítő), kívülről teljesül */
    void *data;          /* a beépített feladatok saját adata (pl. closure, lista, útvonal) */
    int64_t nargs;
    int64_t *args;       /* a hívás argumentumai; a törzs veszi át a tulajdonjogukat */
    int done;
    pthread_mutex_t mu;  /* a done és a waiters védelme */
    aur_task *waiters;   /* a feladatra váró feladatok */
    aur_task *next;      /* láncolás: futási sor vagy várakozók listája */
    aur_ctx ctx;
    void *stack;
    size_t stack_size;
    int64_t lock_depth;  /* -1: a main feladata (nagyobb verem); egyébként 0 */
    int64_t *zar_mely;   /* modulonként: az állapotzár mélysége ebben a feladatban (lustán foglalva) */
    /* rendszer.vedett: a feladat futásidejű hibája nem állítja le a programot, hanem a
     * feladat hibaértékkel (T!) fejeződik be; a visszaugrás pontja a feladat saját vermén van */
    int vedett;
    int vedett_mod;      /* az eredmény becsomagolása: 0 = már T!, 1 = !, 2 = int, 3 = float, 4 = bool, 5 = objektum */
    jmp_buf vedett_pont;
    char *vedett_uzenet;
    int64_t atir_mely;   /* védett feladatban: az átirányítások mélysége az induláskor (io.c) */
    int halasztott;      /* async(:halasztott, …): még nem indult el, az első várakozás indítja */
    int64_t halaszt_maszk; /* halasztott feladatnál: mely argumentumok objektumok (bitenként) */
};


/* Bővíthető puffer a szöveggé alakításhoz. */
typedef struct {
    char *p;
    int64_t len, cap;
} buf;

/* ---- mag ---- */
extern const aur_type aur_string_type, aur_list_int_type, aur_list_float_type, aur_list_bool_type,
    aur_list_obj_type, aur_result_int_type, aur_result_float_type, aur_result_bool_type,
    aur_result_obj_type, aur_closure0_type, aur_list_f32_type, aur_list_u64_type,
    aur_result_f32_type, aur_result_u64_type, aur_atom_type;

void *aur_alloc(const aur_type *type, int64_t size);
/* inline (lapos rekord) listák (3.6) */
void *aur_rekord_masolat(void *elem);
void *aur_lista_laposit(void *p, const aur_type *tipus);
void *aur_lista_dobozol(void *p);
void aur_retain(void *p);
void aur_release(void *p);
void *aur_list_new(const aur_type *type, int64_t cap);
void aur_list_push(void *p, int64_t value);
void *aur_result_ok(const aur_type *t, int64_t value);
void *aur_result_err(const aur_type *t, void *msg);
extern const aur_type aur_bajtok_type;
aur_bajtok *aur_bajtok_uj(void);
void aur_bajtok_hozzaad(aur_bajtok *b, const void *data, int64_t n);

BELSO extern void (*aur_task_destroy_hook)(aur_obj *o);
/* védett feladat indulásakor (hiba = 0) és futásidejű hibája után (hiba = 1): az io réteg itt
 * jegyzi fel, majd állítja vissza az átirányításokat (az async réteg nem hivatkozhat az io-ra) */
BELSO extern void (*aur_vedett_hook)(aur_task *t, int hiba);
/* ha be van állítva, az aur_fail előbb ezt hívja: egy védett feladatban innen nem tér vissza */
BELSO extern void (*aur_fail_hook)(int64_t line, const char *msg);
BELSO void aur_fail(int64_t line, const char *msg) __attribute__((noreturn));
BELSO void aur_div_fail(int64_t divisor, int64_t line);
BELSO void aur_tulcsordulas(int64_t line, int64_t tipus);
BELSO void aur_atvaltas_hiba(int64_t line, int64_t ertek, int64_t forras_u64, int64_t tipus);
BELSO void aur_atvaltas_hiba_float(int64_t line, double ertek, int64_t tipus);
BELSO void *xmalloc(size_t n);
BELSO void aur_report(void);
BELSO aur_str *str_new(const char *data, int64_t len);
BELSO void buf_add(buf *b, const char *s, int64_t n);
BELSO void *buf_to_str(buf *b);
BELSO void *result_err_cstr(const aur_type *t, const char *msg);

/* ---- async ---- */
BELSO extern int nworkers;
BELSO extern int prog_argc;
BELSO extern char **prog_argv;

void *aur_task_new(task_body body, int64_t nargs, int64_t result_kind);
void aur_task_start(void *t);
int64_t aur_await(void *p);
/* blokkoló rendszerhívás körül: a szál addig nem számít a munkaszál-korlátba */
void aur_blokkol_kezd(void);
void aur_blokkol_vege(void);

#endif
