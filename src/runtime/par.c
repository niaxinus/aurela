/* Aurela futtatókörnyezet – párhuzamos listaműveletek (3.6): par_map, par_filter, par_reduce.
 *
 * A lista [0, n) tartománya szeletekre bomlik; minden szelet egy feladat az ütemezőben
 * (async.c), így a munkaszálak között oszlik el, és a hívó a megvárásuk alatt nem foglal szálat.
 * A szeletet a hívási helyhez generált ciklusfüggvény dolgozza fel (codegen.rs: par_ciklus) –
 * abban a lambda közvetlenül hívódik, így beolvadhat és vektorizálódhat.
 *
 * Biztonság: a lista és a closure a hívás alatt csak olvasott (az elemek hivatkozásszáma
 * atomikus), minden szelet a saját kimeneti tartományába ír. Hogy a függvény nem ír
 * modulváltozót, nem ír ki és nem végez I/O-t, azt a fordító igazolja (Cel::Parhuzamos).
 * Kis listán (PAR_MIN alatt) vagy egy szálon minden a hívó szálán, sorosan fut. */

#include "aurela_rt.h"

typedef void (*par_map_fn)(void *f, int64_t *be, int64_t *ki, int64_t tol, int64_t ig);
typedef int64_t (*par_red_fn)(void *f, int64_t *be, int64_t tol, int64_t ig);
typedef int64_t (*par_comb_fn)(void *f, int64_t a, int64_t b);

/* ennél rövidebb listán a feladatok indítása többe kerülne, mint amit nyerünk */
#define PAR_MIN 4096
/* egy szelet legalább ennyi elem */
#define PAR_SZELET_MIN 1024

typedef struct par_munka {
    void *f;
    void *ciklus;
    int64_t *be, *ki;
    int64_t tol, ig, eredmeny;
    int reduce;
} par_munka;

static int64_t par_munka_test(aur_task *t) {
    par_munka *m = t->data;
    if (m->reduce) m->eredmeny = ((par_red_fn)m->ciklus)(m->f, m->be, m->tol, m->ig);
    else ((par_map_fn)m->ciklus)(m->f, m->be, m->ki, m->tol, m->ig);
    return 0;
}

/* hány szeletre bontsuk az n elemet (1: soros futás) */
static int64_t szeletszam(int64_t n) {
    if (n < PAR_MIN || nworkers <= 1) return 1;
    int64_t db = (int64_t)nworkers * 4; /* a szálak közti kiegyenlítéshez több szelet, mint szál */
    if (db > n / PAR_SZELET_MIN) db = n / PAR_SZELET_MIN;
    return db < 1 ? 1 : db;
}

/* A szeletek futtatása feladatokként; reduce esetén a részeredmények a reszek-be. */
static void futtat(void *f, void *ciklus, int64_t *be, int64_t *ki, int64_t n, int64_t db, int reduce, int64_t *reszek) {
    if (db == 1) {
        if (reduce) reszek[0] = ((par_red_fn)ciklus)(f, be, 0, n);
        else ((par_map_fn)ciklus)(f, be, ki, 0, n);
        return;
    }
    par_munka *munkak = calloc((size_t)db, sizeof(par_munka));
    aur_task **feladatok = calloc((size_t)db, sizeof(aur_task *));
    if (!munkak || !feladatok) aur_fail(0, "elfogyott a memória");
    for (int64_t i = 0; i < db; i++) {
        munkak[i] = (par_munka){f, ciklus, be, ki, n * i / db, n * (i + 1) / db, 0, reduce};
        feladatok[i] = aur_task_new(par_munka_test, 0, K_INT);
        feladatok[i]->data = &munkak[i];
        aur_task_start(feladatok[i]);
    }
    for (int64_t i = 0; i < db; i++) {
        aur_await(feladatok[i]);
        if (reduce) reszek[i] = munkak[i].eredmeny;
        aur_release(feladatok[i]);
    }
    free(munkak);
    free(feladatok);
}

/* Az inline (lapos rekord) lista a szeletfüggvényeknek rekordmutatók listájaként megy: a
 * generált ciklus 8 bájtos elemeket olvas. A doboz saját lista (a hívó végén elengedi). */
static aur_list *bemenet(aur_list *l) {
    return aur_inline_lista(l) ? aur_lista_dobozol(l) : l;
}

static void bemenet_vege(aur_list *eredeti, aur_list *doboz) {
    if (doboz != eredeti) aur_release(doboz);
}

/* par_map(f): új lista (a típusleírója out_type), az i. elem f(xs[i]) */
void *aur_par_map(void *lista, void *f, void *ciklus, const aur_type *out_type) {
    aur_list *l = lista, *be = bemenet(l);
    int64_t n = l->len;
    /* inline eredménynél előbb rekordmutatók, a végén lapos lista */
    int inline_ki = out_type->field_kinds[0] == K_INLINE;
    aur_list *ki = aur_list_new(inline_ki ? &aur_list_obj_type : out_type, n);
    futtat(f, ciklus, be->data, ki->data, n, szeletszam(n), 0, NULL);
    ki->len = n;
    bemenet_vege(l, be);
    return inline_ki ? aur_lista_laposit(ki, out_type) : ki;
}

/* par_filter(f): a megtartás jelzői párhuzamosan, az összegyűjtés sorrendben (a lista típusa marad) */
void *aur_par_filter(void *lista, void *f, void *ciklus) {
    aur_list *l = lista, *be = bemenet(l);
    int64_t n = l->len;
    int64_t *jel = malloc((size_t)(n ? n : 1) * 8);
    if (!jel) aur_fail(0, "elfogyott a memória");
    futtat(f, ciklus, be->data, jel, n, szeletszam(n), 0, NULL);
    bemenet_vege(l, be);
    int64_t db = 0;
    for (int64_t i = 0; i < n; i++) db += jel[i] != 0;
    aur_list *ki = aur_list_new(l->h.type, db);
    int obj = l->h.type->field_kinds[0] == K_OBJ;
    for (int64_t i = 0; i < n; i++) {
        if (!jel[i]) continue;
        if (obj) aur_retain((void *)(intptr_t)l->data[i]);
        aur_le_ir(ki, ki->len++, aur_le(l, i));
    }
    free(jel);
    return ki;
}

/* par_reduce(init, f): a szeletek összesítése párhuzamosan (mindegyik az első elemétől), majd
 * sorrendben f(...f(f(init, r0), r1)..., rk) – asszociatív f esetén azonos a soros reduce-szal.
 * Az init saját hivatkozás (a hívó átadja), az eredmény is az. */
int64_t aur_par_reduce(void *lista, void *f, void *ciklus, void *comb, int64_t init) {
    aur_list *l = lista;
    int64_t n = l->len;
    if (n == 0) return init;
    aur_list *be = bemenet(l);
    int64_t db = szeletszam(n);
    int64_t *reszek = malloc((size_t)db * 8);
    if (!reszek) aur_fail(0, "elfogyott a memória");
    futtat(f, ciklus, be->data, NULL, n, db, 1, reszek);
    bemenet_vege(l, be);
    int64_t acc = init;
    for (int64_t i = 0; i < db; i++) acc = ((par_comb_fn)comb)(f, acc, reszek[i]);
    free(reszek);
    return acc;
}
