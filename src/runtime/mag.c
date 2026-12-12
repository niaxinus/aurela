/*
 * Az Aurela futtatókörnyezete.
 *
 * A fordító beépítve tartalmazza, és a generált LLVM IR-rel együtt fordítja.
 *
 * Memóriamodell: minden heapen élő érték (string, lista, rekord) egy közös
 * fejléccel kezdődik: referenciaszámláló + típusleíró. A rc < 0 jelentése
 * „halhatatlan” (statikus literál), ezeket a retain/release nem érinti.
 *
 * Értékszemantika copy-on-write-tal: módosítás előtt a fordító aur_unique-ot
 * hív, ami megosztott (rc != 1) objektumról másolatot készít.
 *
 * Elrendezés (minden mező / listaelem 8 bájtos):
 *   string: { rc, type, len, char data[len + 1] }
 *   lista:  { rc, type, len, cap, int64_t *data }
 *   rekord: { rc, type, mezo0, mezo1, ... }
 *   closure: { rc, type, fuggvenymutato, elkapott0, elkapott1, ... }
 *            (a típusleíró mezőlistájában a 0. a függvénymutató, K_INT-ként)
 *   feladat (Task): lásd aur_task
 *   T! érték:  { rc, type, sikeres (0/1), ertek, hibauzenet (string vagy NULL) }
 *   szótár:    { rc, type, len, cap, n, entries, index, icap } – beszúrási sorrendet
 *              megőrző hash-tábla (a típusleíró mezőfajtái: [kulcs, érték])
 *
 * Párhuzamosság: a feladatok stackful coroutine-ok (saját verem, ucontext), amelyeket
 * N munkaszál futtat; `await`-nél a feladat felfüggesztődik, és bármelyik szálon
 * folytatódhat. Ezért a referenciaszámlálás atomi. A modulváltozókat használó függvények
 * egy közös állapotzárat tartanak (await alatt elengedve).
 */

#include "aurela_rt.h"

static void map_destroy(aur_map *m);
static aur_map *map_clone(aur_map *m);

static const int64_t kind_int[1] = {K_INT};
static const int64_t kind_float[1] = {K_FLOAT};
static const int64_t kind_bool[1] = {K_BOOL};
static const int64_t kind_obj[1] = {K_OBJ};
static const int64_t kind_f32[1] = {K_F32};
static const int64_t kind_u64[1] = {K_U64};

const aur_type aur_string_type = {AUR_STRING, "string", 0, NULL, NULL};
const aur_type aur_atom_type = {AUR_ATOM, "atom", 0, NULL, NULL};
const aur_type aur_list_int_type = {AUR_LIST, "lista", 1, NULL, kind_int};
const aur_type aur_list_float_type = {AUR_LIST, "lista", 1, NULL, kind_float};
const aur_type aur_list_bool_type = {AUR_LIST, "lista", 1, NULL, kind_bool};
const aur_type aur_list_obj_type = {AUR_LIST, "lista", 1, NULL, kind_obj};
const aur_type aur_list_f32_type = {AUR_LIST, "lista", 1, NULL, kind_f32};
const aur_type aur_list_u64_type = {AUR_LIST, "lista", 1, NULL, kind_u64};
/* T! értékek: mezők = sikeres, érték (a T fajtája szerint), hibaüzenet */
static const int64_t kinds_res_int[3] = {K_INT, K_INT, K_OBJ};
static const int64_t kinds_res_float[3] = {K_INT, K_FLOAT, K_OBJ};
static const int64_t kinds_res_bool[3] = {K_INT, K_BOOL, K_OBJ};
static const int64_t kinds_res_obj[3] = {K_INT, K_OBJ, K_OBJ};
static const int64_t kinds_res_f32[3] = {K_INT, K_F32, K_OBJ};
static const int64_t kinds_res_u64[3] = {K_INT, K_U64, K_OBJ};
const aur_type aur_result_int_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_int};
const aur_type aur_result_float_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_float};
const aur_type aur_result_bool_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_bool};
const aur_type aur_result_obj_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_obj};
const aur_type aur_result_f32_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_f32};
const aur_type aur_result_u64_type = {AUR_RESULT, "Result", 3, NULL, kinds_res_u64};
/* környezet nélküli closure (nevesített függvény értékként, elkapás nélküli lambda) */
const aur_type aur_closure0_type = {AUR_CLOSURE, "fn", 1, NULL, kind_int};

/* ---- hibák és diagnosztika ---- */

void (*aur_fail_hook)(int64_t line, const char *msg);

void aur_fail(int64_t line, const char *msg) {
    if (aur_fail_hook) aur_fail_hook(line, msg);
    /* egyszerre több szál is hibázhat (pl. a gpu.* CPU-s szeletei): csak az első jelez és lép
     * ki, a többi megvárja, amíg az exit leállítja a folyamatot */
    static int leall;
    if (__atomic_exchange_n(&leall, 1, __ATOMIC_SEQ_CST))
        for (;;) pause();
    fflush(stdout);
    if (line > 0)
        fprintf(stderr, "futásidejű hiba (%lld. sor): %s\n", (long long)line, msg);
    else
        fprintf(stderr, "futásidejű hiba: %s\n", msg);
    exit(1);
}

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) aur_fail(0, "elfogyott a memória");
    return p;
}

/* AURELA_DEBUG_ARC=1 környezeti változóval kilépéskor kiírja az élő objektumok számát
 * (szivárgáskereséshez; a modulváltozókban tárolt objektumok élve maradnak). */
static int64_t aur_live = 0;

void aur_report(void) {
    if (getenv("AURELA_DEBUG_ARC"))
        fprintf(stderr, "aurela: élő objektumok: %lld\n", (long long)__atomic_load_n(&aur_live, __ATOMIC_SEQ_CST));
}

/* ---- referenciaszámlálás ---- */

void *aur_alloc(const aur_type *type, int64_t size) {
    aur_obj *o = xmalloc((size_t)size);
    o->rc = 1;
    o->type = type;
    __atomic_fetch_add(&aur_live, 1, __ATOMIC_RELAXED);
    return o;
}

/* rc < 0: halhatatlan objektum, sosem változik – ezért elég egy sima olvasás */
void aur_retain(void *p) {
    aur_obj *o = p;
    if (o && __atomic_load_n(&o->rc, __ATOMIC_RELAXED) >= 0) __atomic_fetch_add(&o->rc, 1, __ATOMIC_RELAXED);
}

void aur_release(void *p);
/* A feladat (Task) felszabadítása az async réteg dolga: ő regisztrálja induláskor, így a
 * mag nem függ a fölötte lévő rétegtől. */
void (*aur_task_destroy_hook)(aur_obj *o);

static void aur_destroy(aur_obj *o) {
    const aur_type *t = o->type;
    if (t->kind == AUR_LIST) {
        aur_list *l = (aur_list *)o;
        if (t->field_kinds[0] == K_OBJ)
            for (int64_t i = 0; i < l->len; i++) aur_release((void *)(intptr_t)l->data[i]);
        free(l->data);
    } else if (t->kind == AUR_RECORD || t->kind == AUR_CLOSURE || t->kind == AUR_RESULT || t->kind == AUR_ENUM) {
        aur_record *r = (aur_record *)o;
        for (int64_t i = 0; i < t->nfields; i++)
            if (t->field_kinds[i] == K_OBJ) aur_release((void *)(intptr_t)r->fields[i]);
    } else if (t->kind == AUR_TASK) {
        if (aur_task_destroy_hook) aur_task_destroy_hook(o);
    } else if (t->kind == AUR_MAP) {
        map_destroy((aur_map *)o);
    } else if (t->kind == AUR_BAJTOK) {
        free(((aur_bajtok *)o)->data);
    }
    free(o);
    __atomic_fetch_sub(&aur_live, 1, __ATOMIC_RELAXED);
}

void aur_release(void *p) {
    aur_obj *o = p;
    if (!o || __atomic_load_n(&o->rc, __ATOMIC_RELAXED) < 0) return;
    if (__atomic_fetch_sub(&o->rc, 1, __ATOMIC_ACQ_REL) == 1) aur_destroy(o);
}

/* Copy-on-write: egyedi (rc == 1) objektumot ad vissza; megosztottról másolatot készít,
 * és az eredeti egy hivatkozását elengedi. */
static void *aur_unique_masol(aur_obj *o);

/* A gyors ág (rc == 1) kicsi, hogy az LTO a hívás helyére olvassza (a ciklusban minden
 * írás előtt lefut); a ritka másolás külön, hideg függvényben van. */
void *aur_unique(void *p) {
    aur_obj *o = p;
    if (__builtin_expect(__atomic_load_n(&o->rc, __ATOMIC_ACQUIRE) == 1, 1)) return o;
    return aur_unique_masol(o);
}

/* az előrehozott egyediség (a ciklus előtt / a függvény elején): a helyi változó ott még üres is lehet */
void *aur_unique_n(void *p) { return p ? aur_unique(p) : p; }

__attribute__((noinline, cold)) static void *aur_unique_masol(aur_obj *o) {
    /* a closure, a feladat és a T! érték nem módosítható értékként */
    if (o->type->kind == AUR_MAP) {
        aur_map *copy = map_clone((aur_map *)o);
        aur_release(o);
        return copy;
    }
    if (o->type->kind == AUR_BAJTOK) {
        aur_bajtok *src = (aur_bajtok *)o, *dst = aur_bajtok_uj();
        aur_bajtok_hozzaad(dst, src->data, src->len);
        aur_release(o);
        return dst;
    }
    if (o->type->kind >= AUR_CLOSURE) return o;
    const aur_type *t = o->type;
    aur_obj *copy;
    if (t->kind == AUR_LIST) {
        aur_list *src = (aur_list *)o;
        aur_list *dst = aur_alloc(t, sizeof(aur_list));
        dst->len = src->len;
        dst->cap = src->len;
        dst->data = xmalloc((size_t)(src->len * aur_elemmeret(src)));
        if (src->len) memcpy(dst->data, src->data, (size_t)(src->len * aur_elemmeret(src)));
        if (t->field_kinds[0] == K_OBJ)
            for (int64_t i = 0; i < dst->len; i++) aur_retain((void *)(intptr_t)dst->data[i]);
        copy = &dst->h;
    } else if (t->kind == AUR_RECORD) {
        size_t size = sizeof(aur_obj) + (size_t)t->nfields * 8;
        aur_record *dst = aur_alloc(t, (int64_t)size);
        memcpy(dst->fields, ((aur_record *)o)->fields, (size_t)t->nfields * 8);
        for (int64_t i = 0; i < t->nfields; i++)
            if (t->field_kinds[i] == K_OBJ) aur_retain((void *)(intptr_t)dst->fields[i]);
        copy = &dst->h;
    } else {
        aur_str *src = (aur_str *)o;
        aur_str *dst = aur_alloc(t, (int64_t)(sizeof(aur_str) + src->len + 1));
        dst->len = src->len;
        memcpy(dst->data, src->data, (size_t)src->len + 1);
        copy = &dst->h;
    }
    aur_release(o);
    return copy;
}

/* ---- listák ---- */

void *aur_list_new(const aur_type *type, int64_t cap) {
    aur_list *l = aur_alloc(type, sizeof(aur_list));
    l->len = 0;
    l->cap = cap;
    l->data = cap > 0 ? xmalloc((size_t)(cap * aur_elemmeret_tipus(type))) : NULL;
    return l;
}

/* hely még egy elemnek (a hossz nem változik) */
__attribute__((noinline)) static void lista_bovit_lassu(aur_list *l);
static inline void lista_bovit(aur_list *l) {
    if (__builtin_expect(l->len < l->cap, 1)) return;
    lista_bovit_lassu(l);
}

__attribute__((noinline)) static void lista_bovit_lassu(aur_list *l) {
    int64_t cap = l->cap < 4 ? 4 : l->cap * 2;
    int64_t *data = realloc(l->data, (size_t)(cap * aur_elemmeret(l)));
    if (!data) aur_fail(0, "elfogyott a memória");
    l->data = data;
    l->cap = cap;
}

/* A lista legyen egyedi (aur_unique); az elem tulajdonjoga a listára száll (inline listánál a
 * rekord mezői bemásolódnak, a rekord elengedődik). */
void aur_list_push(void *p, int64_t value) {
    aur_list *l = p;
    lista_bovit(l);
    int64_t k = l->h.type->field_kinds[0];
    /* gyors ág: 8 bájtos elem (a leggyakoribb), egyetlen fajtaolvasással */
    if (__builtin_expect(k != K_BOOL && k != K_INLINE, 1)) {
        l->data[l->len++] = value;
        return;
    }
    if (k == K_BOOL) {
        ((uint8_t *)l->data)[l->len++] = (uint8_t)(value != 0);
        return;
    }
    aur_le_ir(l, l->len++, value);
    aur_release((void *)(intptr_t)value);
}

/* Az inline lista elemének önálló (kupacbeli) másolata: ez mehet értékként tovább. */
void *aur_rekord_masolat(void *elem) {
    aur_record *e = elem;
    const aur_type *rt = e->h.type;
    aur_record *r = aur_alloc(rt, (int64_t)(sizeof(aur_obj) + (size_t)rt->nfields * 8));
    memcpy(r->fields, e->fields, (size_t)rt->nfields * 8);
    return r;
}

/* Az utolsó elem kivétele; a tulajdonjog a hívóra száll (inline listánál másolat). */
int64_t aur_list_pop(void *p, int64_t line) {
    aur_list *l = p;
    if (l->len == 0) aur_fail(line, "pop() üres listán");
    int64_t v = aur_le(l, --l->len);
    if (aur_inline_lista(l)) return (int64_t)(intptr_t)aur_rekord_masolat((void *)(intptr_t)v);
    return v;
}

__attribute__((noinline, cold)) static void lista_hatar_hiba(aur_list *l, int64_t index, int64_t line) {
    char msg[96];
    snprintf(msg, sizeof msg, "index a határon kívül: %lld (a lista hossza: %lld)", (long long)index, (long long)l->len);
    aur_fail(line, msg);
}

/* Az elem címe (8 bájtos hely); a bool lista elemeié az aur_list_at_b (1 bájtos) – a
 * kódgenerátor az elemtípus szerint választ, így a forró ciklusban nincs fajtavizsgálat. */
void *aur_list_at(void *p, int64_t index, int64_t line) {
    aur_list *l = p;
    if (__builtin_expect(index < 0 || index >= l->len, 0)) lista_hatar_hiba(l, index, line);
    return &l->data[index];
}

void *aur_list_at_b(void *p, int64_t index, int64_t line) {
    aur_list *l = p;
    if (__builtin_expect(index < 0 || index >= l->len, 0)) lista_hatar_hiba(l, index, line);
    return (uint8_t *)l->data + index;
}

/* a kódgenerátor saját (beolvasztott) indexelésének hibaága */
__attribute__((noreturn, cold)) void aur_list_hatar(void *p, int64_t index, int64_t line) {
    lista_hatar_hiba(p, index, line);
    __builtin_unreachable();
}

/* Inline lista: az elem (rekordobjektum) címe – kölcsönzött pointer, nem szabad elengedni. */
void *aur_list_at_e(void *p, int64_t index, int64_t line) {
    aur_list *l = p;
    if (__builtin_expect(index < 0 || index >= l->len, 0)) lista_hatar_hiba(l, index, line);
    return (char *)l->data + index * aur_elemmeret(l);
}

/* Inline lista: az elem értékként (saját, kupacbeli másolat). */
void *aur_lista_kimasol(void *p, int64_t index, int64_t line) {
    return aur_rekord_masolat(aur_list_at_e(p, index, line));
}

/* Az elem felülírása egy rekorddal (`xs[i] = r`, és a helyben módosító hívás eredménye): ha r
 * maga az elem, nincs teendő; különben a mezők bemásolódnak, r elengedődik (a tulajdon a hívóé volt). */
void aur_rekord_vissza(void *elem, void *r) {
    if (elem == r) return;
    aur_record *e = elem;
    memcpy(e->fields, ((aur_record *)r)->fields, (size_t)e->h.type->nfields * 8);
    aur_release(r);
}

/* Rekordmutatók listája (pl. a futtatókörnyezet által készített) → inline lista; a régit elengedi. */
void *aur_lista_laposit(void *p, const aur_type *tipus) {
    aur_list *l = p;
    if (l->h.type == tipus) return l;
    aur_list *ki = aur_list_new(tipus, l->len);
    for (int64_t i = 0; i < l->len; i++) aur_le_ir(ki, i, l->data[i]);
    ki->len = l->len;
    aur_release(l);
    return ki;
}

/* Inline lista → rekordmutatók listája (önálló másolatokkal) – a 8 bájtos elemeket váró utakhoz
 * (gpu.c, par.c). A bemenetet nem engedi el. */
void *aur_lista_dobozol(void *p) {
    aur_list *l = p;
    aur_list *ki = aur_list_new(&aur_list_obj_type, l->len);
    for (int64_t i = 0; i < l->len; i++) ki->data[i] = (int64_t)(intptr_t)aur_rekord_masolat((void *)(intptr_t)aur_le(l, i));
    ki->len = l->len;
    return ki;
}

/* ---- stringek ---- */

aur_str *str_new(const char *data, int64_t len) {
    aur_str *s = aur_alloc(&aur_string_type, (int64_t)(sizeof(aur_str) + len + 1));
    s->len = len;
    memcpy(s->data, data, (size_t)len);
    s->data[len] = 0;
    return s;
}

void *aur_str_concat(void *a, void *b) {
    aur_str *x = a, *y = b;
    aur_str *s = aur_alloc(&aur_string_type, (int64_t)(sizeof(aur_str) + x->len + y->len + 1));
    s->len = x->len + y->len;
    memcpy(s->data, x->data, (size_t)x->len);
    memcpy(s->data + x->len, y->data, (size_t)y->len + 1);
    return s;
}


void buf_add(buf *b, const char *s, int64_t n) {
    if (b->len + n + 1 > b->cap) {
        int64_t cap = b->cap ? b->cap * 2 : 64;
        while (cap < b->len + n + 1) cap *= 2;
        b->p = realloc(b->p, (size_t)cap);
        if (!b->p) aur_fail(0, "elfogyott a memória");
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, (size_t)n);
    b->len += n;
    b->p[b->len] = 0;
}

static void buf_str(buf *b, const char *s) { buf_add(b, s, (int64_t)strlen(s)); }

/* float: legfeljebb 15 értékes jegy, egész értéknél ".0" utótaggal (3.0, nem 3) */
static void fmt_float(buf *b, double v) {
    char tmp[40];
    snprintf(tmp, sizeof tmp, "%.15g", v);
    buf_str(b, tmp);
    if (!strpbrk(tmp, ".en")) buf_str(b, ".0");
}

/* f32: a legrövidebb alak, amely visszaolvasva ugyanazt az f32 értéket adja */
static void fmt_f32(buf *b, double v) {
    char tmp[40];
    float f = (float)v;
    for (int p = 1; p <= 9; p++) {
        snprintf(tmp, sizeof tmp, "%.*g", p, (double)f);
        if (strtof(tmp, NULL) == f) break;
    }
    buf_str(b, tmp);
    if (!strpbrk(tmp, ".en")) buf_str(b, ".0");
}

static void fmt_obj(buf *b, aur_obj *o, int quote);

static void fmt_value(buf *b, int64_t bits, int64_t kind) {
    char tmp[32];
    switch (kind) {
    case K_INT:
        snprintf(tmp, sizeof tmp, "%lld", (long long)bits);
        buf_str(b, tmp);
        break;
    case K_FLOAT: {
        double d;
        memcpy(&d, &bits, 8);
        fmt_float(b, d);
        break;
    }
    case K_F32: {
        double d;
        memcpy(&d, &bits, 8);
        fmt_f32(b, d);
        break;
    }
    case K_U64:
        snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)bits);
        buf_str(b, tmp);
        break;
    case K_BOOL:
        buf_str(b, bits ? "true" : "false");
        break;
    default:
        fmt_obj(b, (aur_obj *)(intptr_t)bits, 1);
    }
}

/* quote: a lista / rekord belsejében a stringek idézőjelben jelennek meg */
static void fmt_obj(buf *b, aur_obj *o, int quote) {
    const aur_type *t = o->type;
    if (t->kind == AUR_CLOSURE) {
        buf_str(b, "<fn>");
    } else if (t->kind == AUR_TASK) {
        buf_str(b, strcmp(t->name, "Csatorna") == 0 ? "<csatorna>" : "<task>");
    } else if (t->kind == AUR_MAP) {
        aur_map *m = (aur_map *)o;
        buf_str(b, "{");
        int first = 1;
        for (int64_t i = 0; i < m->n; i++) {
            if (!m->entries[i].alive) continue;
            if (!first) buf_str(b, ", ");
            first = 0;
            fmt_value(b, m->entries[i].key, t->field_kinds[0]);
            buf_str(b, ": ");
            fmt_value(b, m->entries[i].val, t->field_kinds[1]);
        }
        buf_str(b, "}");
    } else if (t->kind == AUR_RESULT) {
        aur_record *r = (aur_record *)o;
        if (r->fields[0]) {
            buf_str(b, "ok(");
            fmt_value(b, r->fields[1], t->field_kinds[1]);
        } else {
            buf_str(b, "hiba(");
            fmt_obj(b, (aur_obj *)(intptr_t)r->fields[2], 1);
        }
        buf_str(b, ")");
    } else if (t->kind == AUR_ATOM) {
        /* mint az Elixirben: önállóan a neve (`ok`), listában, ennesben, szótárban `:ok` */
        aur_str *s = (aur_str *)o;
        if (quote) buf_str(b, ":");
        buf_add(b, s->data, s->len);
    } else if (t->kind == AUR_STRING) {
        aur_str *s = (aur_str *)o;
        if (!quote) {
            buf_add(b, s->data, s->len);
            return;
        }
        buf_str(b, "\"");
        for (int64_t i = 0; i < s->len; i++) {
            char c = s->data[i];
            if (c == '"') buf_str(b, "\\\"");
            else if (c == '\\') buf_str(b, "\\\\");
            else if (c == '\n') buf_str(b, "\\n");
            else if (c == '\t') buf_str(b, "\\t");
            else buf_add(b, &c, 1);
        }
        buf_str(b, "\"");
    } else if (t->kind == AUR_ENUM) {
        /* Valtozat vagy Valtozat(mezo: érték, …); a 0. mező a címke, nem íródik ki */
        aur_record *r = (aur_record *)o;
        buf_str(b, t->name);
        if (t->nfields > 1) {
            buf_str(b, "(");
            for (int64_t i = 1; i < t->nfields; i++) {
                if (i > 1) buf_str(b, ", ");
                const char *n = t->field_names[i];
                if (!(n[0] >= '0' && n[0] <= '9')) {
                    buf_str(b, n);
                    buf_str(b, ": ");
                }
                fmt_value(b, r->fields[i], t->field_kinds[i]);
            }
            buf_str(b, ")");
        }
    } else if (t->kind == AUR_BAJTOK) {
        aur_bajtok *y = (aur_bajtok *)o;
        buf_str(b, "bajtok([");
        char tmp[8];
        for (int64_t i = 0; i < y->len; i++) {
            snprintf(tmp, sizeof tmp, i ? ", %u" : "%u", y->data[i]);
            buf_str(b, tmp);
        }
        buf_str(b, "])");
    } else if (t->kind == AUR_LIST) {
        aur_list *l = (aur_list *)o;
        buf_str(b, "[");
        for (int64_t i = 0; i < l->len; i++) {
            if (i) buf_str(b, ", ");
            fmt_value(b, aur_le(l, i), t->field_kinds[0]);
        }
        buf_str(b, "]");
    } else if (t->kind == AUR_RECORD && t->name[0] == 0) {
        /* ennes: (érték, érték) */
        aur_record *r = (aur_record *)o;
        buf_str(b, "(");
        for (int64_t i = 0; i < t->nfields; i++) {
            if (i) buf_str(b, ", ");
            fmt_value(b, r->fields[i], t->field_kinds[i]);
        }
        buf_str(b, ")");
    } else {
        aur_record *r = (aur_record *)o;
        buf_str(b, t->name);
        buf_str(b, "(");
        for (int64_t i = 0; i < t->nfields; i++) {
            if (i) buf_str(b, ", ");
            buf_str(b, t->field_names[i]);
            buf_str(b, ": ");
            fmt_value(b, r->fields[i], t->field_kinds[i]);
        }
        buf_str(b, ")");
    }
}

void *buf_to_str(buf *b) {
    aur_str *s = str_new(b->p ? b->p : "", b->len);
    free(b->p);
    return s;
}

void *aur_str_from_int(int64_t v) {
    buf b = {0};
    fmt_value(&b, v, K_INT);
    return buf_to_str(&b);
}

void *aur_str_from_float(double v) {
    buf b = {0};
    fmt_float(&b, v);
    return buf_to_str(&b);
}

void *aur_str_from_bool(int64_t v) { return str_new(v ? "true" : "false", v ? 4 : 5); }

void *aur_str_from_obj(void *p) {
    aur_obj *o = p;
    if (o->type->kind == AUR_STRING) {
        aur_retain(o);
        return o;
    }
    if (o->type->kind == AUR_ATOM) {
        aur_str *s = p;
        return str_new(s->data, s->len);
    }
    buf b = {0};
    fmt_obj(&b, o, 0);
    return buf_to_str(&b);
}

/* ---- UTF-8 stringek: a hossz és az index karakterben értendő ---- */

static int is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

static int64_t utf8_count(const char *p, int64_t n) {
    int64_t c = 0;
    for (int64_t i = 0; i < n; i++) c += !is_cont((unsigned char)p[i]);
    return c;
}

/* az i-edik karakter bájtpozíciója (i == karakterszám esetén a vége) */
static int64_t utf8_offset(const char *p, int64_t n, int64_t index) {
    int64_t c = 0;
    for (int64_t i = 0; i < n; i++) {
        if (!is_cont((unsigned char)p[i])) {
            if (c == index) return i;
            c++;
        }
    }
    return n;
}

static int64_t utf8_len_at(const char *p, int64_t n, int64_t off) {
    int64_t e = off + 1;
    while (e < n && is_cont((unsigned char)p[e])) e++;
    return e - off;
}

/* egy kódpont dekódolása; *len-be a bájthossz */
static uint32_t utf8_decode(const unsigned char *p, int64_t n, int64_t *len) {
    unsigned c = p[0];
    if (c < 0x80 || n < 2) { *len = 1; return c; }
    if ((c >> 5) == 6 && n >= 2) { *len = 2; return ((c & 0x1F) << 6) | (p[1] & 0x3F); }
    if ((c >> 4) == 14 && n >= 3) { *len = 3; return ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); }
    if (n >= 4) { *len = 4; return ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); }
    *len = 1;
    return c;
}

static void utf8_encode(buf *b, uint32_t cp) {
    char t[4];
    if (cp < 0x80) { t[0] = (char)cp; buf_add(b, t, 1); }
    else if (cp < 0x800) { t[0] = (char)(0xC0 | (cp >> 6)); t[1] = (char)(0x80 | (cp & 0x3F)); buf_add(b, t, 2); }
    else if (cp < 0x10000) {
        t[0] = (char)(0xE0 | (cp >> 12)); t[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); t[2] = (char)(0x80 | (cp & 0x3F));
        buf_add(b, t, 3);
    } else {
        t[0] = (char)(0xF0 | (cp >> 18)); t[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        t[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); t[3] = (char)(0x80 | (cp & 0x3F));
        buf_add(b, t, 4);
    }
}

int64_t aur_str_chars(void *p) { aur_str *s = p; return utf8_count(s->data, s->len); }

int64_t aur_str_bytes(void *p) { return ((aur_str *)p)->len; }

void *aur_str_at(void *p, int64_t index, int64_t line) {
    aur_str *s = p;
    int64_t n = utf8_count(s->data, s->len);
    if (index < 0 || index >= n) {
        char msg[96];
        snprintf(msg, sizeof msg, "index a határon kívül: %lld (a szöveg hossza: %lld)", (long long)index, (long long)n);
        aur_fail(line, msg);
    }
    int64_t off = utf8_offset(s->data, s->len, index);
    return str_new(s->data + off, utf8_len_at(s->data, s->len, off));
}

/* szelet(a, b): az [a, b) karaktertartomány; a határok a szöveghez igazodnak */
void *aur_str_slice(void *p, int64_t a, int64_t b) {
    aur_str *s = p;
    int64_t n = utf8_count(s->data, s->len);
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (a >= b) return str_new("", 0);
    int64_t x = utf8_offset(s->data, s->len, a), y = utf8_offset(s->data, s->len, b);
    return str_new(s->data + x, y - x);
}

static const char *find_bytes(aur_str *s, aur_str *sub, int64_t from) {
    if (sub->len == 0) return s->data + from;
    return memmem(s->data + from, (size_t)(s->len - from), sub->data, (size_t)sub->len);
}

/* keres(minta): az első előfordulás karakterindexe, vagy -1 */
int64_t aur_str_find(void *p, void *q) {
    aur_str *s = p;
    const char *hit = find_bytes(s, q, 0);
    return hit ? utf8_count(s->data, hit - s->data) : -1;
}

int64_t aur_str_contains(void *p, void *q) { return find_bytes(p, q, 0) != NULL; }

int64_t aur_str_starts(void *p, void *q) {
    aur_str *s = p, *t = q;
    return t->len <= s->len && memcmp(s->data, t->data, (size_t)t->len) == 0;
}

int64_t aur_str_ends(void *p, void *q) {
    aur_str *s = p, *t = q;
    return t->len <= s->len && memcmp(s->data + s->len - t->len, t->data, (size_t)t->len) == 0;
}

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* darabol(elvalaszto): üres elválasztóval a szóközök mentén darabol */
void *aur_str_split(void *p, void *q) {
    aur_str *s = p, *sep = q;
    aur_list *out = aur_list_new(&aur_list_obj_type, 0);
    if (sep->len == 0) {
        int64_t i = 0;
        while (i < s->len) {
            while (i < s->len && is_space(s->data[i])) i++;
            int64_t j = i;
            while (j < s->len && !is_space(s->data[j])) j++;
            if (j > i) aur_list_push(out, (int64_t)(intptr_t)str_new(s->data + i, j - i));
            i = j;
        }
        return out;
    }
    int64_t from = 0;
    for (;;) {
        const char *hit = find_bytes(s, sep, from);
        int64_t end = hit ? hit - s->data : s->len;
        aur_list_push(out, (int64_t)(intptr_t)str_new(s->data + from, end - from));
        if (!hit) break;
        from = end + sep->len;
    }
    return out;
}

void *aur_str_replace(void *p, void *q, void *r) {
    aur_str *s = p, *what = q, *with = r;
    if (what->len == 0) return str_new(s->data, s->len);
    buf b = {0};
    int64_t from = 0;
    const char *hit;
    while ((hit = find_bytes(s, what, from))) {
        buf_add(&b, s->data + from, hit - s->data - from);
        buf_add(&b, with->data, with->len);
        from = hit - s->data + what->len;
    }
    buf_add(&b, s->data + from, s->len - from);
    return buf_to_str(&b);
}

static void *map_case(aur_str *s, int upper) {
    buf b = {0};
    int64_t i = 0;
    while (i < s->len) {
        int64_t n;
        uint32_t cp = utf8_decode((const unsigned char *)s->data + i, s->len - i, &n);
        utf8_encode(&b, (uint32_t)(upper ? towupper((wint_t)cp) : towlower((wint_t)cp)));
        i += n;
    }
    return buf_to_str(&b);
}

void *aur_str_upper(void *p) { return map_case(p, 1); }
void *aur_str_lower(void *p) { return map_case(p, 0); }

void *aur_str_trim(void *p) {
    aur_str *s = p;
    int64_t a = 0, b = s->len;
    while (a < b && is_space(s->data[a])) a++;
    while (b > a && is_space(s->data[b - 1])) b--;
    return str_new(s->data + a, b - a);
}

void *aur_str_repeat(void *p, int64_t n) {
    aur_str *s = p;
    buf b = {0};
    for (int64_t i = 0; i < n; i++) buf_add(&b, s->data, s->len);
    return buf_to_str(&b);
}

void *aur_str_chars_list(void *p) {
    aur_str *s = p;
    aur_list *out = aur_list_new(&aur_list_obj_type, utf8_count(s->data, s->len));
    int64_t i = 0;
    while (i < s->len) {
        int64_t n = utf8_len_at(s->data, s->len, i);
        aur_list_push(out, (int64_t)(intptr_t)str_new(s->data + i, n));
        i += n;
    }
    return out;
}

/* atom("név") (3.5): futásidőben készült atom. Halhatatlan (rc = -1), és nevenként egyszer jön
 * létre (kis hasítótábla), így az atom("…") hívások nem foglalnak újra és újra. */
static int atom_zar; /* spinzár (az önálló módban nincs pthread) */
static void atom_zar_fel(void) {
    while (__atomic_exchange_n(&atom_zar, 1, __ATOMIC_ACQUIRE)) {}
}
static void atom_zar_le(void) { __atomic_store_n(&atom_zar, 0, __ATOMIC_RELEASE); }
static aur_str **atomok;
static int64_t atom_db, atom_kap;

void *aur_atom_szovegbol(void *p) {
    aur_str *s = p;
    uint64_t h = 1469598103934665603ull;
    for (int64_t i = 0; i < s->len; i++) h = (h ^ (unsigned char)s->data[i]) * 1099511628211ull;
    atom_zar_fel();
    if ((atom_db + 1) * 2 > atom_kap) {
        int64_t uj_kap = atom_kap ? atom_kap * 2 : 64;
        aur_str **uj = calloc((size_t)uj_kap, sizeof(aur_str *));
        if (!uj) aur_fail(0, "elfogyott a memória");
        for (int64_t i = 0; i < atom_kap; i++) {
            aur_str *a = atomok[i];
            if (!a) continue;
            uint64_t g = 1469598103934665603ull;
            for (int64_t j = 0; j < a->len; j++) g = (g ^ (unsigned char)a->data[j]) * 1099511628211ull;
            uint64_t k = g & (uint64_t)(uj_kap - 1);
            while (uj[k]) k = (k + 1) & (uint64_t)(uj_kap - 1);
            uj[k] = a;
        }
        free(atomok);
        atomok = uj;
        atom_kap = uj_kap;
    }
    uint64_t k = h & (uint64_t)(atom_kap - 1);
    while (atomok[k]) {
        aur_str *a = atomok[k];
        if (a->len == s->len && memcmp(a->data, s->data, (size_t)s->len) == 0) {
            atom_zar_le();
            return a;
        }
        k = (k + 1) & (uint64_t)(atom_kap - 1);
    }
    aur_str *a = malloc(sizeof(aur_str) + (size_t)s->len + 1);
    if (!a) aur_fail(0, "elfogyott a memória");
    a->h.rc = -1;
    a->h.type = &aur_atom_type;
    a->len = s->len;
    memcpy(a->data, s->data, (size_t)s->len);
    a->data[s->len] = 0;
    atomok[k] = a;
    atom_db++;
    atom_zar_le();
    return a;
}

/* bájtonkénti (kódpont szerinti) rendezés: <0, 0, >0 */
int64_t aur_str_cmp(void *p, void *q) {
    aur_str *s = p, *t = q;
    int64_t n = s->len < t->len ? s->len : t->len;
    int c = memcmp(s->data, t->data, (size_t)n);
    if (c) return c;
    return (s->len > t->len) - (s->len < t->len);
}

/* ---- listafüggvények (a bemenetet nem módosítják, új listát adnak) ---- */

void *aur_list_join(void *p, void *q) {
    aur_list *l = p;
    aur_str *sep = q;
    buf b = {0};
    for (int64_t i = 0; i < l->len; i++) {
        if (i) buf_add(&b, sep->data, sep->len);
        aur_str *s = (aur_str *)(intptr_t)l->data[i];
        buf_add(&b, s->data, s->len);
    }
    return buf_to_str(&b);
}

static aur_list *list_copy_range(aur_list *l, int64_t a, int64_t b) {
    int64_t n = b - a;
    aur_list *out = aur_list_new(l->h.type, n);
    int64_t m = aur_elemmeret(l);
    if (n > 0) memcpy(out->data, (char *)l->data + a * m, (size_t)(n * m));
    out->len = n;
    if (l->h.type->field_kinds[0] == K_OBJ)
        for (int64_t i = 0; i < n; i++) aur_retain((void *)(intptr_t)out->data[i]);
    return out;
}

void *aur_list_slice(void *p, int64_t a, int64_t b) {
    aur_list *l = p;
    if (a < 0) a = 0;
    if (b > l->len) b = l->len;
    if (a > b) a = b;
    return list_copy_range(l, a, b);
}

void *aur_list_reversed(void *p) {
    aur_list *out = list_copy_range(p, 0, ((aur_list *)p)->len);
    /* elemméretű csere (8 bájtos minta, bájt vagy teljes inline rekord) */
    int64_t m = aur_elemmeret(out);
    char tmp[256], *buf = m <= (int64_t)sizeof tmp ? tmp : xmalloc((size_t)m);
    for (int64_t i = 0, j = out->len - 1; i < j; i++, j--) {
        char *a = (char *)out->data + i * m, *b = (char *)out->data + j * m;
        memcpy(buf, a, (size_t)m);
        memcpy(a, b, (size_t)m);
        memcpy(b, buf, (size_t)m);
    }
    if (buf != tmp) free(buf);
    return out;
}

static int cmp_int(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_float(const void *a, const void *b) {
    double x, y;
    memcpy(&x, a, 8);
    memcpy(&y, b, 8);
    return (x > y) - (x < y);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_str(const void *a, const void *b) {
    return (int)aur_str_cmp((void *)(intptr_t)*(const int64_t *)a, (void *)(intptr_t)*(const int64_t *)b);
}

/* rendez(): növekvő sorrend (int, float, bool, string) – stabil a mergesort miatt nem kell,
 * az azonos elemek felcserélése nem látható */
void *aur_list_sorted(void *p) {
    aur_list *out = list_copy_range(p, 0, ((aur_list *)p)->len);
    int64_t k = out->h.type->field_kinds[0];
    if (k == K_BOOL) {
        /* bájtos bool lista: előre a hamisak (számlálással) */
        int64_t igaz = 0;
        for (int64_t i = 0; i < out->len; i++) igaz += aur_le(out, i) != 0;
        for (int64_t i = 0; i < out->len; i++) aur_le_ir(out, i, i >= out->len - igaz);
        return out;
    }
    qsort(out->data, (size_t)out->len, 8,
          k == K_FLOAT || k == K_F32 ? cmp_float : k == K_OBJ ? cmp_str : k == K_U64 ? cmp_u64 : cmp_int);
    return out;
}

static int value_eq(int64_t x, int64_t y, int64_t kind);

int64_t aur_list_index(void *p, int64_t v) {
    aur_list *l = p;
    for (int64_t i = 0; i < l->len; i++)
        if (value_eq(aur_le(l, i), v, l->h.type->field_kinds[0])) return i;
    return -1;
}

int64_t aur_list_contains(void *p, int64_t v) { return aur_list_index(p, v) >= 0; }

/* torol(i): az i-edik elem eltávolítása (a lista legyen egyedi) */
void aur_list_remove(void *p, int64_t i, int64_t line) {
    aur_list *l = p;
    aur_list_at(l, i, line);
    if (l->h.type->field_kinds[0] == K_OBJ) aur_release((void *)(intptr_t)l->data[i]);
    int64_t m = aur_elemmeret(l);
    memmove((char *)l->data + i * m, (char *)l->data + (i + 1) * m, (size_t)((l->len - i - 1) * m));
    l->len--;
}

/* beszur(i, x): beszúrás az i-edik helyre (0 <= i <= hossz); az elem tulajdonjoga a listáé */
void aur_list_insert(void *p, int64_t i, int64_t v, int64_t line) {
    aur_list *l = p;
    if (i < 0 || i > l->len) {
        char msg[96];
        snprintf(msg, sizeof msg, "beszúrási index a határon kívül: %lld (a lista hossza: %lld)",
                 (long long)i, (long long)l->len);
        aur_fail(line, msg);
    }
    lista_bovit(l);
    l->len++;
    int64_t m = aur_elemmeret(l);
    memmove((char *)l->data + (i + 1) * m, (char *)l->data + i * m, (size_t)((l->len - 1 - i) * m));
    aur_le_ir(l, i, v);
    if (aur_inline_lista(l)) aur_release((void *)(intptr_t)v);
}

/* ---- math ---- */

double aur_math_gyok(double x) { return sqrt(x); }
double aur_math_hatvany(double x, double y) { return pow(x, y); }
double aur_math_sin(double x) { return sin(x); }
double aur_math_cos(double x) { return cos(x); }
double aur_math_tan(double x) { return tan(x); }
double aur_math_ln(double x) { return log(x); }
double aur_math_exp(double x) { return exp(x); }
double aur_math_lefele(double x) { return floor(x); }
double aur_math_felfele(double x) { return ceil(x); }
double aur_math_kerekit(double x) { return round(x); }
double aur_math_abs_float(double x) { return fabs(x); }
int64_t aur_math_abs_int(int64_t x) { return x < 0 ? -x : x; }
double aur_math_min_float(double a, double b) { return a < b ? a : b; }
double aur_math_max_float(double a, double b) { return a > b ? a : b; }
int64_t aur_math_min_int(int64_t a, int64_t b) { return a < b ? a : b; }
int64_t aur_math_max_int(int64_t a, int64_t b) { return a > b ? a : b; }

/* szálanként külön véletlenszám-generátor (xorshift64*) */
static uint64_t rng_next(void) {
    static __thread uint64_t state;
    if (!state) state = (uint64_t)time(NULL) ^ ((uint64_t)(uintptr_t)&state << 1) ^ 0x9E3779B97F4A7C15ull;
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 0x2545F4914F6CDD1Dull;
}

/* veletlen(): egyenletes eloszlású szám a [0, 1) tartományban */
double aur_math_veletlen(void) { return (double)(rng_next() >> 11) * (1.0 / 9007199254740992.0); }

/* veletlen_egesz(a, b): egész szám az [a, b) tartományban */
int64_t aur_math_veletlen_egesz(int64_t a, int64_t b) {
    if (b <= a) return a;
    return a + (int64_t)(rng_next() % (uint64_t)(b - a));
}

/* ---- T! értékek ---- */

void *aur_result_ok(const aur_type *t, int64_t value) {
    aur_record *r = aur_alloc(t, sizeof(aur_obj) + 24);
    r->fields[0] = 1;
    r->fields[1] = value;
    r->fields[2] = 0;
    return r;
}

/* a hibaüzenet tulajdonjoga a hibaértékre száll */
void *aur_result_err(const aur_type *t, void *msg) {
    aur_record *r = aur_alloc(t, sizeof(aur_obj) + 24);
    r->fields[0] = 0;
    r->fields[1] = 0;
    r->fields[2] = (int64_t)(intptr_t)msg;
    return r;
}

void *result_err_cstr(const aur_type *t, const char *msg) {
    return aur_result_err(t, str_new(msg, (int64_t)strlen(msg)));
}

/* try a main-ben: a kezeletlen hiba leállítja a programot */
/* Egész osztás hibája: nulla osztó, vagy a legkisebb int osztása -1-gyel. */
void aur_div_fail(int64_t divisor, int64_t line) {
    aur_fail(line, divisor == 0 ? "osztás nullával" : "egész túlcsordulás osztásnál");
}

static void fmt_obj(buf *b, aur_obj *o, int quote);

void aur_result_fail(void *p, int64_t line) {
    aur_record *r = p;
    aur_obj *hiba = (aur_obj *)(intptr_t)r->fields[2];
    char text[1024];
    if (hiba->type->kind == AUR_STRING) {
        aur_str *msg = (aur_str *)hiba;
        snprintf(text, sizeof text, "kezeletlen hiba: %.*s", (int)(msg->len > 900 ? 900 : msg->len), msg->data);
    } else {
        /* összetett hiba (T!E): a hibaérték kiírt alakja */
        buf b = {0};
        fmt_obj(&b, hiba, 1);
        snprintf(text, sizeof text, "kezeletlen hiba: %.*s", (int)(b.len > 900 ? 900 : b.len), b.p ? b.p : "");
        free(b.p);
    }
    aur_fail(line, text);
}

/* egesz(): a szöveg egész számként (körülötte szóköz megengedett) */
void *aur_str_to_int(void *p) {
    aur_str *s = p;
    char *end;
    errno = 0;
    long long v = strtoll(s->data, &end, 10);
    while (*end && is_space(*end)) end++;
    if (s->len == 0 || end == s->data || *end || errno) {
        char msg[256];
        snprintf(msg, sizeof msg, "nem egész szám: \"%.200s\"", s->data);
        return result_err_cstr(&aur_result_int_type, msg);
    }
    return aur_result_ok(&aur_result_int_type, v);
}

/* tort(): a szöveg lebegőpontos számként */
void *aur_str_to_float(void *p) {
    aur_str *s = p;
    char *end;
    errno = 0;
    double v = strtod(s->data, &end);
    while (*end && is_space(*end)) end++;
    if (s->len == 0 || end == s->data || *end || errno) {
        char msg[256];
        snprintf(msg, sizeof msg, "nem szám: \"%.200s\"", s->data);
        return result_err_cstr(&aur_result_float_type, msg);
    }
    int64_t bits;
    memcpy(&bits, &v, 8);
    return aur_result_ok(&aur_result_float_type, bits);
}

/* ---- szótár ---- */

static const aur_type *list_type_for(int64_t kind) {
    switch (kind) {
    case K_INT: return &aur_list_int_type;
    case K_FLOAT: return &aur_list_float_type;
    case K_BOOL: return &aur_list_bool_type;
    case K_F32: return &aur_list_f32_type;
    case K_U64: return &aur_list_u64_type;
    default: return &aur_list_obj_type;
    }
}

static uint64_t key_hash(int64_t key, int64_t kind) {
    if (kind == K_OBJ) {
        aur_str *s = (aur_str *)(intptr_t)key;
        uint64_t h = 1469598103934665603ull;
        for (int64_t i = 0; i < s->len; i++) h = (h ^ (unsigned char)s->data[i]) * 1099511628211ull;
        return h;
    }
    /* egész kulcs: identitás (mint a Python dict-je) – az egymás utáni kulcsok egymás melletti
     * helyre kerülnek, így a keresés gyorsítótár-barát; a csomósodás ellen a perturbált
     * próbálkozás véd (map_kov) */
    /* (a felső fél behajtva: a csak felső biteken eltérő kulcsok se essenek egy helyre) */
    if (kind == K_INT || kind == K_U64) return (uint64_t)key ^ ((uint64_t)key >> 32);
    uint64_t z = (uint64_t)key + 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static int key_eq(int64_t a, int64_t b, int64_t kind) {
    if (kind == K_OBJ) {
        aur_str *x = (aur_str *)(intptr_t)a, *y = (aur_str *)(intptr_t)b;
        return x->len == y->len && memcmp(x->data, y->data, (size_t)x->len) == 0;
    }
    return a == b;
}

/* A próbálkozási sorozat (a CPython dict-jéé): a hash felső bitjei is beleszólnak, így a
 * gyenge (identitás-) hash sem csomósodik; minden hely sorra kerül, ha a perturb elfogy. */
static inline uint64_t map_kov(uint64_t i, uint64_t *perturb, uint64_t mask) {
    *perturb >>= 5;
    return (i * 5 + *perturb + 1) & mask;
}

static int64_t map_find(aur_map *m, int64_t key, uint64_t h) {
    if (m->icap == 0) return -1;
    int64_t kind = m->h.type->field_kinds[0];
    uint64_t mask = (uint64_t)m->icap - 1, perturb = h;
    for (uint64_t i = h & mask;; i = map_kov(i, &perturb, mask)) {
        int64_t slot = m->index[i];
        if (slot == 0) return -1;
        map_entry *e = &m->entries[slot - 1];
        if (e->alive && e->hash == h && key_eq(e->key, key, kind)) return slot - 1;
    }
}

/* új tömbök a megadott kapacitással; az élő bejegyzések sorrendben átkerülnek */
static void map_rebuild(aur_map *m, int64_t cap) {
    map_entry *entries = xmalloc((size_t)cap * sizeof(map_entry));
    int64_t n = 0;
    for (int64_t i = 0; i < m->n; i++)
        if (m->entries[i].alive) entries[n++] = m->entries[i];
    int64_t icap = 8;
    while (icap < cap * 2) icap *= 2;
    int64_t *index = calloc((size_t)icap, sizeof(int64_t));
    if (!index) aur_fail(0, "elfogyott a memória");
    for (int64_t i = 0; i < n; i++) {
        uint64_t mask = (uint64_t)(icap - 1), perturb = entries[i].hash;
        uint64_t j = entries[i].hash & mask;
        while (index[j]) j = map_kov(j, &perturb, mask);
        index[j] = i + 1;
    }
    free(m->entries);
    free(m->index);
    m->entries = entries;
    m->index = index;
    m->icap = icap;
    m->cap = cap;
    m->n = n;
}

void *aur_map_new(const aur_type *type) {
    aur_map *m = aur_alloc(type, sizeof(aur_map));
    memset((char *)m + sizeof(aur_obj), 0, sizeof(aur_map) - sizeof(aur_obj));
    return m;
}

static void map_destroy(aur_map *m) {
    const int64_t *k = m->h.type->field_kinds;
    for (int64_t i = 0; i < m->n; i++) {
        if (!m->entries[i].alive) continue;
        if (k[0] == K_OBJ) aur_release((void *)(intptr_t)m->entries[i].key);
        if (k[1] == K_OBJ) aur_release((void *)(intptr_t)m->entries[i].val);
    }
    free(m->entries);
    free(m->index);
}

static aur_map *map_clone(aur_map *src) {
    aur_map *m = aur_map_new(src->h.type);
    const int64_t *k = src->h.type->field_kinds;
    m->entries = xmalloc((size_t)(src->n ? src->n : 1) * sizeof(map_entry));
    for (int64_t i = 0; i < src->n; i++) {
        map_entry e = src->entries[i];
        m->entries[i] = e;
        if (!e.alive) continue;
        if (k[0] == K_OBJ) aur_retain((void *)(intptr_t)e.key);
        if (k[1] == K_OBJ) aur_retain((void *)(intptr_t)e.val);
    }
    m->n = src->n;
    m->len = src->len;
    map_rebuild(m, src->len < 4 ? 8 : src->len * 2);
    return m;
}

/* A kulcs értékhelye. Ha nincs ilyen kulcs: create esetén létrehozza (érték: 0, a kulcsot
 * megtartja), különben futásidejű hiba. Íráshoz a szótár legyen egyedi (aur_unique). */
int64_t *aur_map_slot(void *p, int64_t key, int64_t create, int64_t line) {
    aur_map *m = p;
    int64_t kind = m->h.type->field_kinds[0];
    uint64_t h = key_hash(key, kind);
    int64_t i = map_find(m, key, h);
    if (i >= 0) return &m->entries[i].val;
    if (!create) {
        buf b = {0};
        buf_str(&b, "nincs ilyen kulcs a szótárban: ");
        fmt_value(&b, key, kind);
        aur_fail(line, b.p);
    }
    if (m->n + 1 > m->cap || (m->n + 1) * 2 > m->icap) map_rebuild(m, m->len < 4 ? 8 : m->len * 2);
    if (kind == K_OBJ) aur_retain((void *)(intptr_t)key);
    i = m->n++;
    m->entries[i] = (map_entry){key, 0, h, 1};
    uint64_t mask = (uint64_t)(m->icap - 1), perturb = h;
    uint64_t j = h & mask;
    while (m->index[j]) j = map_kov(j, &perturb, mask);
    m->index[j] = i + 1;
    m->len++;
    return &m->entries[i].val;
}

int64_t aur_map_has(void *p, int64_t key) {
    aur_map *m = p;
    return map_find(m, key, key_hash(key, m->h.type->field_kinds[0])) >= 0;
}

/* kap(k, alap): az érték, vagy ha nincs ilyen kulcs, az alapérték (saját referenciaként) */
int64_t aur_map_get_or(void *p, int64_t key, int64_t def) {
    aur_map *m = p;
    int64_t i = map_find(m, key, key_hash(key, m->h.type->field_kinds[0]));
    int64_t v = i >= 0 ? m->entries[i].val : def;
    if (m->h.type->field_kinds[1] == K_OBJ) aur_retain((void *)(intptr_t)v);
    return v;
}

/* torol(k): a szótár legyen egyedi */
void aur_map_delete(void *p, int64_t key) {
    aur_map *m = p;
    const int64_t *k = m->h.type->field_kinds;
    int64_t i = map_find(m, key, key_hash(key, k[0]));
    if (i < 0) return;
    if (k[0] == K_OBJ) aur_release((void *)(intptr_t)m->entries[i].key);
    if (k[1] == K_OBJ) aur_release((void *)(intptr_t)m->entries[i].val);
    m->entries[i].alive = 0;
    m->len--;
}

static void *map_column(aur_map *m, int which) {
    int64_t kind = m->h.type->field_kinds[which];
    aur_list *out = aur_list_new(list_type_for(kind), m->len);
    for (int64_t i = 0; i < m->n; i++) {
        if (!m->entries[i].alive) continue;
        int64_t v = which == 0 ? m->entries[i].key : m->entries[i].val;
        if (kind == K_OBJ) aur_retain((void *)(intptr_t)v);
        aur_list_push(out, v);
    }
    return out;
}

void *aur_map_keys(void *p) { return map_column(p, 0); }
void *aur_map_values(void *p) { return map_column(p, 1); }

/* ---- bit modul (a műveletek a generált kódban vannak, itt csak a szöveges alak) ---- */

/* bit.szoveg(x, w): az alsó w bit (1..64-re igazítva) kettes számrendszerben, pl. "00000101" */
void *aur_bit_szoveg(int64_t x, int64_t w) {
    if (w < 1) w = 1;
    if (w > 64) w = 64;
    char tmp[65];
    for (int64_t i = 0; i < w; i++) tmp[i] = ((uint64_t)x >> (w - 1 - i)) & 1 ? '1' : '0';
    return str_new(tmp, w);
}

/* bit.ertek(s): kettes számrendszerű szöveg értéke ("1010", "0b1010", "1111_0000"), legfeljebb 64 bit */
void *aur_bit_ertek(void *p) {
    aur_str *s = p;
    const char *c = s->data, *end = s->data + s->len;
    while (c < end && is_space(*c)) c++;
    while (end > c && is_space(end[-1])) end--;
    if (end - c >= 2 && c[0] == '0' && (c[1] == 'b' || c[1] == 'B')) c += 2;
    uint64_t v = 0;
    int digits = 0, ok = c < end;
    for (; c < end && ok; c++) {
        if (*c == '_') continue;
        if ((*c != '0' && *c != '1') || digits == 64) ok = 0;
        else { v = (v << 1) | (uint64_t)(*c - '0'); digits++; }
    }
    if (!ok || digits == 0) {
        char msg[256];
        snprintf(msg, sizeof msg, "nem kettes számrendszerű szám (legfeljebb 64 bit): \"%.200s\"", s->data);
        return result_err_cstr(&aur_result_int_type, msg);
    }
    return aur_result_ok(&aur_result_int_type, (int64_t)v);
}

/* ---- egyenlőség (mély összehasonlítás) ---- */

int64_t aur_eq(void *a, void *b);
int64_t aur_map_has(void *p, int64_t key);
int64_t aur_map_get_or(void *p, int64_t key, int64_t def);

static int value_eq(int64_t x, int64_t y, int64_t kind)  {
    if (kind == K_FLOAT || kind == K_F32) {
        double dx, dy;
        memcpy(&dx, &x, 8);
        memcpy(&dy, &y, 8);
        return dx == dy;
    }
    /* K_INLINE: az inline lista eleme is rekordobjektum (rá mutató pointer) */
    if (kind == K_OBJ || kind == K_INLINE) return (int)aur_eq((void *)(intptr_t)x, (void *)(intptr_t)y);
    return x == y;
}

int64_t aur_eq(void *a, void *b) {
    aur_obj *x = a;
    const aur_type *t = x->type;
    if (t->kind == AUR_MAP) {
        aur_map *m = a, *n = b;
        if (m->len != n->len) return 0;
        for (int64_t i = 0; i < m->n; i++) {
            if (!m->entries[i].alive) continue;
            if (!aur_map_has(n, m->entries[i].key)) return 0;
            int64_t v = aur_map_get_or(n, m->entries[i].key, 0);
            int eq = value_eq(m->entries[i].val, v, t->field_kinds[1]);
            if (t->field_kinds[1] == K_OBJ) aur_release((void *)(intptr_t)v);
            if (!eq) return 0;
        }
        return 1;
    }
    if (t->kind == AUR_ENUM) {
        /* különböző változat: különböző típusleíró; azonos változatnál a mezők */
        if (((aur_obj *)b)->type != t) return 0;
        aur_record *r = a, *q = b;
        for (int64_t i = 0; i < t->nfields; i++)
            if (!value_eq(r->fields[i], q->fields[i], t->field_kinds[i])) return 0;
        return 1;
    }
    if (t->kind == AUR_BAJTOK) {
        aur_bajtok *p = a, *q = b;
        return p->len == q->len && (p->len == 0 || memcmp(p->data, q->data, (size_t)p->len) == 0);
    }
    if (t->kind == AUR_ATOM) {
        /* a literálok programonként egyszer léteznek; az atom("…")-mal készült név szerint egyezik */
        if (a == b) return 1;
        aur_str *s = a, *u = b;
        return s->len == u->len && memcmp(s->data, u->data, (size_t)s->len) == 0;
    }
    if (t->kind >= AUR_CLOSURE) return a == b;
    if (t->kind == AUR_STRING) {
        aur_str *s = a, *u = b;
        return s->len == u->len && memcmp(s->data, u->data, (size_t)s->len) == 0;
    }
    if (t->kind == AUR_LIST) {
        aur_list *l = a, *m = b;
        if (l->len != m->len) return 0;
        for (int64_t i = 0; i < l->len; i++)
            if (!value_eq(aur_le(l, i), aur_le(m, i), t->field_kinds[0])) return 0;
        return 1;
    }
    aur_record *r = a, *q = b;
    for (int64_t i = 0; i < t->nfields; i++)
        if (!value_eq(r->fields[i], q->fields[i], t->field_kinds[i])) return 0;
    return 1;
}

/* ---- kiírás (szálbiztos: egy sor egyben jelenik meg) ---- */

static void print_line(const char *data, int64_t len) {
    flockfile(stdout);
    fwrite(data, 1, (size_t)len, stdout);
    putc_unlocked('\n', stdout);
    funlockfile(stdout);
}

static void print_buf(buf *b) {
    print_line(b->p ? b->p : "", b->len);
    free(b->p);
}

void aur_print_int(int64_t v) {
    buf b = {0};
    fmt_value(&b, v, K_INT);
    print_buf(&b);
}

void aur_print_u64(int64_t v) {
    buf b = {0};
    fmt_value(&b, v, K_U64);
    print_buf(&b);
}

void aur_print_f32(double v) {
    buf b = {0};
    fmt_f32(&b, v);
    print_buf(&b);
}

void *aur_str_from_u64(int64_t v) {
    buf b = {0};
    fmt_value(&b, v, K_U64);
    return buf_to_str(&b);
}

/* mutato: kiírva a címe hexadecimálisan (null: mutato(null)) */
static void fmt_mutato(buf *b, void *p) {
    char tmp[40];
    if (p) snprintf(tmp, sizeof tmp, "mutato(%p)", p);
    else snprintf(tmp, sizeof tmp, "mutato(null)");
    buf_str(b, tmp);
}

void aur_print_mutato(void *p) {
    buf b = {0};
    fmt_mutato(&b, p);
    print_buf(&b);
}

void *aur_str_from_mutato(void *p) {
    buf b = {0};
    fmt_mutato(&b, p);
    return buf_to_str(&b);
}

void *aur_str_from_f32(double v) {
    buf b = {0};
    fmt_f32(&b, v);
    return buf_to_str(&b);
}

/* ---- bájtsor (bajtok) ---- */

const aur_type aur_bajtok_type = {AUR_BAJTOK, "bajtok", 0, NULL, NULL};

aur_bajtok *aur_bajtok_uj(void) {
    aur_bajtok *b = aur_alloc(&aur_bajtok_type, sizeof(aur_bajtok));
    b->len = 0;
    b->cap = 0;
    b->data = NULL;
    return b;
}

static void bajtok_hely(aur_bajtok *b, int64_t kell) {
    if (kell <= b->cap) return;
    int64_t uj = b->cap ? b->cap * 2 : 16;
    while (uj < kell) uj *= 2;
    b->data = realloc(b->data, (size_t)uj);
    if (!b->data) aur_fail(0, "elfogyott a memória");
    b->cap = uj;
}

void aur_bajtok_hozzaad(aur_bajtok *b, const void *data, int64_t n) {
    if (n <= 0) return;
    bajtok_hely(b, b->len + n);
    memcpy(b->data + b->len, data, (size_t)n);
    b->len += n;
}

static void bajtok_hatar(aur_bajtok *b, int64_t i, int64_t n, int64_t line) {
    if (i < 0 || n > b->len || i > b->len - n) {
        char msg[160];
        if (n == 1) snprintf(msg, sizeof msg, "index a bájtsor határán kívül: %lld (a hossza: %lld)", (long long)i, (long long)b->len);
        else snprintf(msg, sizeof msg, "%lld bájt a(z) %lld. helytől nem fér el a bájtsorban (a hossza: %lld)",
                      (long long)n, (long long)i, (long long)b->len);
        aur_fail(line, msg);
    }
}

void *aur_bajtok_nullak(int64_t n, int64_t line) {
    if (n < 0) aur_fail(line, "negatív bájtsorhossz");
    aur_bajtok *b = aur_bajtok_uj();
    bajtok_hely(b, n);
    if (n) memset(b->data, 0, (size_t)n);
    b->len = n;
    return b;
}

void *aur_bajtok_szovegbol(aur_str *s) {
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, s->data, s->len);
    return b;
}

/* [u8] vagy [int] listából; az intnél a 0..255-ön kívüli elem futásidejű hiba */
void *aur_bajtok_listabol(aur_list *l, int64_t line) {
    aur_bajtok *b = aur_bajtok_uj();
    bajtok_hely(b, l->len);
    for (int64_t i = 0; i < l->len; i++) {
        int64_t v = l->data[i];
        if (v < 0 || v > 255) {
            char msg[120];
            snprintf(msg, sizeof msg, "a lista %lld. eleme nem bájt (0..255): %lld", (long long)i, (long long)v);
            aur_fail(line, msg);
        }
        b->data[i] = (uint8_t)v;
    }
    b->len = l->len;
    return b;
}

int64_t aur_bajtok_at(aur_bajtok *b, int64_t i, int64_t line) {
    bajtok_hatar(b, i, 1, line);
    return b->data[i];
}

/* a hely egyedi (a fordító előtte aur_unique-ot hív) */
void aur_bajtok_ir(aur_bajtok *b, int64_t i, int64_t x, int64_t line) {
    bajtok_hatar(b, i, 1, line);
    b->data[i] = (uint8_t)x;
}

void aur_bajtok_push(aur_bajtok *b, int64_t x) {
    uint8_t c = (uint8_t)x;
    aur_bajtok_hozzaad(b, &c, 1);
}

int64_t aur_bajtok_pop(aur_bajtok *b, int64_t line) {
    if (b->len == 0) aur_fail(line, "pop() üres bájtsoron");
    return b->data[--b->len];
}

void aur_bajtok_hozzafuz(aur_bajtok *b, aur_bajtok *c) { aur_bajtok_hozzaad(b, c->data, c->len); }

void *aur_bajtok_concat(aur_bajtok *a, aur_bajtok *c) {
    aur_bajtok *b = aur_bajtok_uj();
    bajtok_hely(b, a->len + c->len);
    aur_bajtok_hozzaad(b, a->data, a->len);
    aur_bajtok_hozzaad(b, c->data, c->len);
    return b;
}

/* szelet(a, z): [a, z) a határokhoz igazítva, mint a listáknál */
void *aur_bajtok_szelet(aur_bajtok *b, int64_t a, int64_t z) {
    if (a < 0) a = 0;
    if (z > b->len) z = b->len;
    aur_bajtok *u = aur_bajtok_uj();
    if (z > a) aur_bajtok_hozzaad(u, b->data + a, z - a);
    return u;
}

/* érvényes UTF-8-e (túl hosszú kódolás, helyettesítő tartomány és 10FFFF fölötti érték nélkül) */
static int64_t utf8_hibahely(const uint8_t *s, int64_t n) {
    int64_t i = 0;
    while (i < n) {
        uint8_t c = s[i];
        int k;
        uint32_t cp;
        if (c < 0x80) { i++; continue; }
        else if (c >= 0xC2 && c <= 0xDF) { k = 1; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { k = 2; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { k = 3; cp = c & 0x07; }
        else return i;
        for (int j = 1; j <= k; j++) {
            if (i + j >= n || (s[i + j] & 0xC0) != 0x80) return i;
            cp = (cp << 6) | (s[i + j] & 0x3F);
        }
        if ((k == 2 && cp < 0x800) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) return i;
        i += k + 1;
    }
    return -1;
}

/* szoveg(): a bájtok UTF-8 szövegként (string!); érvénytelen kódolásnál hiba a hellyel */
void *aur_bajtok_szoveg(aur_bajtok *b) {
    int64_t hol = utf8_hibahely(b->data, b->len);
    if (hol >= 0) {
        char msg[120];
        snprintf(msg, sizeof msg, "érvénytelen UTF-8 a(z) %lld. bájtnál", (long long)hol);
        return result_err_cstr(&aur_result_obj_type, msg);
    }
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)str_new((const char *)b->data, b->len));
}

void *aur_bajtok_lista(aur_bajtok *b) {
    aur_list *l = aur_list_new(&aur_list_int_type, b->len);
    for (int64_t i = 0; i < b->len; i++) aur_list_push(l, b->data[i]);
    return l;
}

void *aur_bajtok_hex(aur_bajtok *b) {
    static const char jegy[] = "0123456789abcdef";
    buf o = {0};
    for (int64_t i = 0; i < b->len; i++) {
        char p[2] = {jegy[b->data[i] >> 4], jegy[b->data[i] & 15]};
        buf_add(&o, p, 2);
    }
    return buf_to_str(&o);
}

/* keres(minta): az első előfordulás helye, vagy -1 */
int64_t aur_bajtok_keres(aur_bajtok *b, aur_bajtok *m) {
    if (m->len == 0) return 0;
    for (int64_t i = 0; i + m->len <= b->len; i++)
        if (b->data[i] == m->data[0] && memcmp(b->data + i, m->data, (size_t)m->len) == 0) return i;
    return -1;
}

/* fix szélességű egész olvasása az i. helytől, nagy (be) vagy kis (le) végű bájtsorrendben */
static uint64_t bajtok_szam(aur_bajtok *b, int64_t i, int n, int nagy, int64_t line) {
    bajtok_hatar(b, i, n, line);
    uint64_t v = 0;
    for (int k = 0; k < n; k++) {
        uint64_t c = b->data[i + (nagy ? k : n - 1 - k)];
        v = (v << 8) | c;
    }
    return v;
}

int64_t aur_bajtok_u16_be(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 2, 1, line); }
int64_t aur_bajtok_u16_le(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 2, 0, line); }
int64_t aur_bajtok_u32_be(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 4, 1, line); }
int64_t aur_bajtok_u32_le(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 4, 0, line); }
int64_t aur_bajtok_u64_be(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 8, 1, line); }
int64_t aur_bajtok_u64_le(aur_bajtok *b, int64_t i, int64_t line) { return (int64_t)bajtok_szam(b, i, 8, 0, line); }

/* packed record mezője (a határt a hívó, a generált `Rekord.olvas` már ellenőrizte): n bájt
 * nagy végű sorrendben, előjelesnél előjellel kiterjesztve (a fix számok tárolt alakja) */
int64_t aur_bajtok_mezo(aur_bajtok *b, int64_t i, int64_t n, int64_t elojeles) {
    uint64_t v = bajtok_szam(b, i, (int)n, 1, 0);
    if (elojeles && n < 8) {
        uint64_t elojel = 1ull << (n * 8 - 1);
        v = (v ^ elojel) - elojel;
    }
    return (int64_t)v;
}

/* ---- fix szélességű számok hibái (a tipus kódja: bitszám * 2 + előjeles) ---- */

static void tipusnev(char *ki, size_t n, int64_t tipus) {
    snprintf(ki, n, "%c%lld", (tipus & 1) ? 'i' : 'u', (long long)(tipus >> 1));
}

void aur_tulcsordulas(int64_t line, int64_t tipus) {
    char nev[16], msg[160];
    tipusnev(nev, sizeof nev, tipus);
    snprintf(msg, sizeof msg, "túlcsordulás: az eredmény nem fér el a(z) %s típusban (körbeforduló művelet: +%% -%% *%%)", nev);
    aur_fail(line, msg);
}

/* egészből: az érték előjelesként (forras_u64 = 0) vagy előjel nélküliként (1) értendő */
void aur_atvaltas_hiba(int64_t line, int64_t ertek, int64_t forras_u64, int64_t tipus) {
    char nev[16], msg[120];
    if (tipus == 0) snprintf(nev, sizeof nev, "int");
    else tipusnev(nev, sizeof nev, tipus);
    if (forras_u64) snprintf(msg, sizeof msg, "átváltás: %llu nem fér el a(z) %s típusban", (unsigned long long)ertek, nev);
    else snprintf(msg, sizeof msg, "átváltás: %lld nem fér el a(z) %s típusban", (long long)ertek, nev);
    aur_fail(line, msg);
}

void aur_atvaltas_hiba_float(int64_t line, double ertek, int64_t tipus) {
    char nev[16], msg[120];
    if (tipus == 0) snprintf(nev, sizeof nev, "int");
    else tipusnev(nev, sizeof nev, tipus);
    snprintf(msg, sizeof msg, "átváltás: %.17g nem fér el a(z) %s típusban", ertek, nev);
    aur_fail(line, msg);
}

void aur_print_bool(int64_t v) { print_line(v ? "true" : "false", v ? 4 : 5); }

void aur_print_float(double v) {
    buf b = {0};
    fmt_float(&b, v);
    print_buf(&b);
}

void aur_print_obj(void *p) {
    aur_obj *o = p;
    if (o->type->kind == AUR_STRING) {
        aur_str *s = p;
        print_line(s->data, s->len);
        return;
    }
    buf b = {0};
    fmt_obj(&b, o, 0);
    print_buf(&b);
}

