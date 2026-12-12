/*
 * Az Aurela futtatókörnyezete – memoria réteg: nyers memória az unsafe module-ok C-hívásaihoz.
 *
 * A `memoria` modul csak unsafe module-ban importálható; a függvények nem ellenőrzik a
 * mutatót (a hibás cím a program összeomlását okozza, mint C-ben). A foglalás és az írás
 * mérete viszont ellenőrzött, és az olvasott adat mindig másolat (bajtok, string).
 */
#include "aurela_rt.h"

/* memoria.foglal(n): n nullázott bájt (C-pufferhez); felszabadítás: memoria.felszabadit */
void *aur_memoria_foglal(int64_t n) {
    if (n < 0) aur_fail(0, "memoria.foglal: negatív méret");
    void *p = calloc(1, n ? (size_t)n : 1);
    if (!p) aur_fail(0, "elfogyott a memória");
    return p;
}

void aur_memoria_felszabadit(void *p) { free(p); }

void *aur_memoria_null(void) { return NULL; }

void *aur_memoria_eltol(void *p, int64_t n) { return (char *)p + n; }

/* n bájt másolata bájtsorként */
void *aur_memoria_olvas_bajtok(void *p, int64_t n) {
    if (n < 0) aur_fail(0, "memoria.olvas_bajtok: negatív méret");
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, p, n);
    return b;
}

void aur_memoria_ir_bajtok(void *p, aur_bajtok *b) {
    if (b->len) memcpy(p, b->data, (size_t)b->len);
}

/* NUL-lal zárt C-szöveg másolata (null mutatónál üres szöveg) */
void *aur_memoria_szoveg(const char *p) {
    if (!p) return str_new("", 0);
    return str_new(p, (int64_t)strlen(p));
}

/* a szöveg C-másolata (NUL-lal zárva); felszabadítás: memoria.felszabadit */
void *aur_memoria_szovegbol(aur_str *s) {
    char *p = malloc((size_t)s->len + 1);
    if (!p) aur_fail(0, "elfogyott a memória");
    memcpy(p, s->data, (size_t)s->len + 1);
    return p;
}

/* számok a gép bájtsorrendjében (a C-struktúrák mezőihez) */
int64_t aur_memoria_olvas_u8(const void *p) { uint8_t v; memcpy(&v, p, 1); return v; }
int64_t aur_memoria_olvas_i32(const void *p) { int32_t v; memcpy(&v, p, 4); return v; }
int64_t aur_memoria_olvas_u32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
int64_t aur_memoria_olvas_u64(const void *p) { uint64_t v; memcpy(&v, p, 8); return (int64_t)v; }
int64_t aur_memoria_olvas_int(const void *p) { int64_t v; memcpy(&v, p, 8); return v; }
void *aur_memoria_olvas_mutato(const void *p) { void *v; memcpy(&v, p, sizeof v); return v; }
void aur_memoria_ir_u8(void *p, int64_t v) { uint8_t x = (uint8_t)v; memcpy(p, &x, 1); }
void aur_memoria_ir_i32(void *p, int64_t v) { int32_t x = (int32_t)v; memcpy(p, &x, 4); }
void aur_memoria_ir_u32(void *p, int64_t v) { uint32_t x = (uint32_t)v; memcpy(p, &x, 4); }
void aur_memoria_ir_u64(void *p, int64_t v) { memcpy(p, &v, 8); }
void aur_memoria_ir_int(void *p, int64_t v) { memcpy(p, &v, 8); }
void aur_memoria_ir_mutato(void *p, void *q) { memcpy(p, &q, sizeof q); }
