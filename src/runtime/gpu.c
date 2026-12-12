/*
 * Az Aurela futtatókörnyezete – gpu réteg.
 */
#include "aurela_rt.h"

/* ==================================================================================
 * GPU: gpu.map / gpu.reduce OpenCL-lel (futás közben betöltve), CPU-s visszaeséssel
 * ================================================================================== */

/* A fordító által generált hívási leíró (lásd codegen: aur.gpu.site.N). */
typedef struct aur_gpu_site {
    const unsigned char *spirv; /* a beágyazott SPIR-V modul (minden kernel benne van) */
    const int64_t *spirv_len;
    const char *kernel;
    int64_t op;        /* 0: map, 1: reduce, 2: zip */
    int64_t elem_kind; /* K_* */
    int64_t out_kind;
    int64_t uses_f64;  /* 64 bites float kell hozzá (cl_khr_fp64) */
    void *cpu;         /* CPU-változat: map: void(f, be, ki, tol, ig); reduce: i64(f, be, tol, ig) */
    void *comb;        /* reduce: i64(f, a, b) */
    int64_t elem2_kind; /* zip: a második lista elemfajtája */
    int64_t elem_mezok;  /* rekordelemnél a mezők száma (0: számelem) */
    int64_t elem2_mezok;
} aur_gpu_site;

/* A kernel hibapuffere (lásd gpu.rs): [0] zár / jelző, [1] fajta, [2] sor, [3..5] adatok. */
enum { H_OSZTAS_NULLA = 1, H_OSZTAS_TUL, H_TULCSORDULAS, H_ATVALT, H_ATVALT_FLOAT, H_ATVALT_F32 };

/* A GPU-n történt futásidejű hiba: ugyanaz az üzenet, mint a CPU-s változaté. */
static void gpu_hiba(const int64_t *h) {
    int64_t sor = h[2];
    switch (h[1]) {
    case H_OSZTAS_NULLA: aur_div_fail(0, sor); break;
    case H_OSZTAS_TUL: aur_div_fail(-1, sor); break;
    case H_TULCSORDULAS: aur_tulcsordulas(sor, h[3]); break;
    case H_ATVALT: aur_atvaltas_hiba(sor, h[3], h[4], h[5]); break;
    case H_ATVALT_FLOAT: {
        double d;
        memcpy(&d, &h[3], 8);
        aur_atvaltas_hiba_float(sor, d, h[4]);
        break;
    }
    case H_ATVALT_F32: {
        uint32_t b = (uint32_t)h[3];
        float f;
        memcpy(&f, &b, 4);
        aur_atvaltas_hiba_float(sor, (double)f, h[4]);
        break;
    }
    }
    aur_fail(sor, "ismeretlen GPU-hiba");
}

typedef void (*cpu_map_fn)(void *, int64_t *, int64_t *, int64_t, int64_t);
typedef int64_t (*cpu_reduce_fn)(void *, int64_t *, int64_t, int64_t);
typedef int64_t (*comb_fn)(void *, int64_t, int64_t);
typedef void (*cpu_zip_fn)(void *, int64_t *, int64_t *, int64_t, int64_t, int64_t *);

typedef int32_t cl_int;
typedef uint32_t cl_uint;
typedef void *clh;

static struct {
    pthread_mutex_t mu;
    int state; /* 0: még nem próbált, 1: elérhető, -1: nincs */
    int fp64;
    char name[256];
    clh ctx, dev, queue, prog;
    const unsigned char *prog_src;
    cl_int (*GetPlatformIDs)(cl_uint, clh *, cl_uint *);
    cl_int (*GetDeviceIDs)(clh, uint64_t, cl_uint, clh *, cl_uint *);
    cl_int (*GetDeviceInfo)(clh, cl_uint, size_t, void *, size_t *);
    clh (*CreateContext)(void *, cl_uint, clh *, void *, void *, cl_int *);
    clh (*CreateCommandQueueWithProperties)(clh, clh, void *, cl_int *);
    clh (*CreateProgramWithIL)(clh, const void *, size_t, cl_int *);
    cl_int (*BuildProgram)(clh, cl_uint, clh *, const char *, void *, void *);
    cl_int (*GetProgramBuildInfo)(clh, clh, cl_uint, size_t, void *, size_t *);
    clh (*CreateKernel)(clh, const char *, cl_int *);
    clh (*CreateBuffer)(clh, uint64_t, size_t, void *, cl_int *);
    cl_int (*SetKernelArg)(clh, cl_uint, size_t, const void *);
    cl_int (*EnqueueNDRangeKernel)(clh, clh, cl_uint, const size_t *, const size_t *, const size_t *, cl_uint, void *, void *);
    cl_int (*EnqueueReadBuffer)(clh, clh, cl_uint, size_t, size_t, void *, cl_uint, void *, void *);
    cl_int (*Finish)(clh);
    cl_int (*ReleaseMemObject)(clh);
    cl_int (*ReleaseKernel)(clh);
} G = {.mu = PTHREAD_MUTEX_INITIALIZER};

static int gpu_debug(void) { return getenv("AURELA_GPU_DEBUG") != NULL; }

/* Az OpenCL betöltése és az első GPU kiválasztása (a G.mu zár alatt hívandó). */
static int gpu_init_locked(void) {
    if (G.state) return G.state > 0;
    G.state = -1;
    const char *env = getenv("AURELA_GPU");
    if (env && strcmp(env, "0") == 0) return 0;
#ifdef AUR_STATIKUS
    /* statikus binárisba nem tölthető be megosztott könyvtár: a gpu.* a CPU-szálakon fut */
    return 0;
#else
    void *lib = dlopen("libOpenCL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 0;
#define LOAD(n) if (!(*(void **)&G.n = dlsym(lib, "cl" #n))) return 0
    LOAD(GetPlatformIDs); LOAD(GetDeviceIDs); LOAD(GetDeviceInfo); LOAD(CreateContext);
    LOAD(CreateCommandQueueWithProperties); LOAD(CreateProgramWithIL); LOAD(BuildProgram);
    LOAD(GetProgramBuildInfo); LOAD(CreateKernel); LOAD(CreateBuffer); LOAD(SetKernelArg);
    LOAD(EnqueueNDRangeKernel); LOAD(EnqueueReadBuffer); LOAD(Finish); LOAD(ReleaseMemObject);
    LOAD(ReleaseKernel);
#undef LOAD
    /* egyes meghajtók figyelmeztetést írnak a hibakimenetre az inicializáláskor: elnémítjuk */
    fflush(stderr);
    int saved = dup(2), devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0 && !gpu_debug()) dup2(devnull, 2);
    clh plats[8];
    cl_uint np = 0;
    int ok = G.GetPlatformIDs(8, plats, &np) == 0;
    if (saved >= 0) { dup2(saved, 2); close(saved); }
    if (devnull >= 0) close(devnull);
    if (!ok) return 0;
    for (cl_uint i = 0; i < np && !G.dev; i++) {
        cl_uint nd = 0;
        if (G.GetDeviceIDs(plats[i], 4 /* CL_DEVICE_TYPE_GPU */, 1, &G.dev, &nd) != 0 || nd == 0) G.dev = NULL;
    }
    if (!G.dev) return 0;
    cl_int e;
    G.ctx = G.CreateContext(NULL, 1, &G.dev, NULL, NULL, &e);
    if (e) return 0;
    G.queue = G.CreateCommandQueueWithProperties(G.ctx, G.dev, NULL, &e);
    if (e) return 0;
    G.GetDeviceInfo(G.dev, 0x102B /* CL_DEVICE_NAME */, sizeof G.name, G.name, NULL);
    char ext[8192] = {0};
    G.GetDeviceInfo(G.dev, 0x1030 /* CL_DEVICE_EXTENSIONS */, sizeof ext - 1, ext, NULL);
    G.fp64 = strstr(ext, "cl_khr_fp64") != NULL;
    G.state = 1;
    return 1;
#endif
}

/* A beágyazott SPIR-V modul felépítése (egyszer). */
static int gpu_program_locked(const aur_gpu_site *s) {
    if (G.prog && G.prog_src == s->spirv) return 1;
    cl_int e;
    clh prog = G.CreateProgramWithIL(G.ctx, s->spirv, (size_t)*s->spirv_len, &e);
    if (e) return 0;
    if (G.BuildProgram(prog, 1, &G.dev, "", NULL, NULL) != 0) {
        if (gpu_debug()) {
            char log[16384] = {0};
            G.GetProgramBuildInfo(prog, G.dev, 0x1183, sizeof log - 1, log, NULL);
            fprintf(stderr, "aurela gpu: a kernel fordítása nem sikerült:\n%s\n", log);
        }
        return 0;
    }
    G.prog = prog;
    G.prog_src = s->spirv;
    return 1;
}

/* Az elkapott változók (closure-mezők) kernelargumentumként. */
static int gpu_set_captures(clh k, void *closure, cl_uint first) {
    aur_obj *o = closure;
    const aur_type *t = o->type;
    for (int64_t i = 1; i < t->nfields; i++) {
        int64_t bits = ((aur_record *)o)->fields[i];
        if (t->field_kinds[i] == K_F32) {
            /* az f32 a closure-ben double-ként áll, a kernel float-ot vár */
            double d;
            memcpy(&d, &bits, 8);
            float f = (float)d;
            if (G.SetKernelArg(k, first + (cl_uint)(i - 1), 4, &f) != 0) return 0;
        } else if (G.SetKernelArg(k, first + (cl_uint)(i - 1), 8, &bits) != 0) {
            return 0;
        }
    }
    return 1;
}

static size_t round_up(size_t n, size_t m) { return (n + m - 1) / m * m; }

/* Lista a GPU-pufferbe: az f32 elemek 4 bájtos float-ként (a GPU-nak így nem kell 64 bites
 * float), a többi 8 bájtos mintaként. *meret: a puffer mérete; a visszaadott tömböt a hívó szabadítja
 * fel, ha nem azonos a lista adatával. */
static void *gpu_bemenet(aur_list *l, int64_t fajta, int64_t mezok, size_t *meret) {
    if (mezok > 0) {
        /* rekordok: a mezők elemenként egymás után, 8 bájton (az f32 az alsó 4 bájton float) */
        int64_t *d = xmalloc((size_t)(l->len ? l->len : 1) * (size_t)mezok * 8);
        for (int64_t i = 0; i < l->len; i++) {
            aur_record *r = (aur_record *)(intptr_t)l->data[i];
            const int64_t *fajtak = r->h.type->field_kinds;
            for (int64_t k = 0; k < mezok; k++) {
                int64_t v = r->fields[k];
                if (fajtak[k] == K_F32) {
                    double x;
                    memcpy(&x, &v, 8);
                    float f = (float)x;
                    uint32_t b;
                    memcpy(&b, &f, 4);
                    v = (int64_t)b;
                }
                d[i * mezok + k] = v;
            }
        }
        *meret = (size_t)l->len * (size_t)mezok * 8;
        return d;
    }
    if (fajta != K_F32) {
        *meret = (size_t)l->len * 8;
        return l->data;
    }
    float *f = xmalloc((size_t)(l->len ? l->len : 1) * 4);
    for (int64_t i = 0; i < l->len; i++) {
        double d;
        memcpy(&d, &l->data[i], 8);
        f[i] = (float)d;
    }
    *meret = (size_t)l->len * 4;
    return f;
}

/* Kernel futtatása a GPU-n; out: n (map / zip) vagy m (reduce) elem. Sikertelenség esetén 0. */
static int gpu_run(const aur_gpu_site *s, aur_list *in, aur_list *in2, void *closure, int64_t *out, int64_t chunk, int64_t m) {
    int64_t n = in->len;
    const char *min_env = getenv("AURELA_GPU_MIN");
    int64_t min_n = min_env ? atoll(min_env) : 1024;
    if (n < min_n || n == 0) return 0;
    pthread_mutex_lock(&G.mu);
    int ok = gpu_init_locked() && (!s->uses_f64 || G.fp64) && gpu_program_locked(s);
    if (!ok) {
        pthread_mutex_unlock(&G.mu);
        return 0;
    }
    cl_int e;
    clh k = G.CreateKernel(G.prog, s->kernel, &e);
    clh bin = NULL, bin2 = NULL, bout = NULL;
    int64_t outn = s->op == 1 ? m : n;
    /* a kimenet elemei: f32-nél 4 bájtosak (reduce-nál az elemfajta, egyébként a kimenet fajtája) */
    int ki_f32 = (s->op == 1 ? s->elem_kind : s->out_kind) == K_F32;
    size_t m1 = 0, m2 = 0;
    void *h1 = gpu_bemenet(in, s->elem_kind, s->elem_mezok, &m1);
    void *h2 = in2 ? gpu_bemenet(in2, s->elem2_kind, s->elem2_mezok, &m2) : NULL;
    int64_t hiba[6] = {0};
    clh bhiba = NULL;
    if (!e) bin = G.CreateBuffer(G.ctx, 4 | 32 /* READ_ONLY | COPY_HOST_PTR */, m1, h1, &e);
    if (!e) bhiba = G.CreateBuffer(G.ctx, 1 | 32 /* READ_WRITE | COPY_HOST_PTR */, sizeof hiba, hiba, &e);
    if (!e && in2) bin2 = G.CreateBuffer(G.ctx, 4 | 32, m2, h2, &e);
    if (!e) bout = G.CreateBuffer(G.ctx, 2 /* WRITE_ONLY */, (size_t)outn * (ki_f32 ? 4 : 8), NULL, &e);
    if (!e) e = G.SetKernelArg(k, 0, sizeof(clh), &bin);
    if (!e) e = G.SetKernelArg(k, 1, sizeof(clh), &bout);
    if (!e) e = G.SetKernelArg(k, 2, 8, &n);
    if (!e) e = G.SetKernelArg(k, 3, sizeof(clh), &bhiba);
    cl_uint first = 4;
    if (!e && s->op == 1) {
        e = G.SetKernelArg(k, 4, 8, &chunk);
        first = 5;
    }
    if (!e && s->op == 2) {
        e = G.SetKernelArg(k, 4, sizeof(clh), &bin2);
        first = 5;
    }
    if (!e && !gpu_set_captures(k, closure, first)) e = -1;
    size_t global = round_up((size_t)(s->op == 1 ? m : n), 64);
    if (!e) e = G.EnqueueNDRangeKernel(G.queue, k, 1, NULL, &global, NULL, 0, NULL, NULL);
    float *ki_f = ki_f32 ? xmalloc((size_t)(outn ? outn : 1) * 4) : NULL;
    if (!e) e = G.EnqueueReadBuffer(G.queue, bout, 1, 0, (size_t)outn * (ki_f32 ? 4 : 8), ki_f32 ? (void *)ki_f : (void *)out, 0, NULL, NULL);
    if (!e) e = G.EnqueueReadBuffer(G.queue, bhiba, 1, 0, sizeof hiba, hiba, 0, NULL, NULL);
    if (!e) e = G.Finish(G.queue);
    if (!e && ki_f32)
        for (int64_t i = 0; i < outn; i++) {
            double d = ki_f[i];
            memcpy(&out[i], &d, 8);
        }
    free(ki_f);
    if (h1 != in->data) free(h1);
    if (in2 && h2 != in2->data) free(h2);
    if (bin2) G.ReleaseMemObject(bin2);
    if (bhiba) G.ReleaseMemObject(bhiba);
    if (bin) G.ReleaseMemObject(bin);
    if (bout) G.ReleaseMemObject(bout);
    if (k) G.ReleaseKernel(k);
    pthread_mutex_unlock(&G.mu);
    if (gpu_debug())
        fprintf(stderr, "aurela gpu: %s %s %lld elem a GPU-n (%s)\n", e ? "SIKERTELEN" : "kész:",
                s->op == 0 ? "map" : s->op == 2 ? "zip" : "reduce", (long long)n, G.name);
    if (!e && (int32_t)hiba[0] != 0) gpu_hiba(hiba);
    return e == 0;
}

/* ---- CPU-s visszaesés: a feladat szeletekre bontva, több feladatban (szálon) fut ---- */

typedef struct gpu_job {
    const aur_gpu_site *site;
    void *closure;
    int64_t *in, *out;
    int64_t start, end, result;
    int64_t *in2;
} gpu_job;

static int64_t gpu_job_body(aur_task *t) {
    gpu_job *j = t->data;
    if (j->site->op == 0) ((cpu_map_fn)j->site->cpu)(j->closure, j->in, j->out, j->start, j->end);
    else if (j->site->op == 2) ((cpu_zip_fn)j->site->cpu)(j->closure, j->in, j->out, j->start, j->end, j->in2);
    else j->result = ((cpu_reduce_fn)j->site->cpu)(j->closure, j->in, j->start, j->end);
    return 0;
}

/* A [0, n) tartomány feldolgozása szeletenként; reduce esetén a részeredmények a partials-ba. */
static int64_t cpu_parallel(const aur_gpu_site *s, aur_list *in, aur_list *in2, void *closure, int64_t *out, int64_t *partials) {
    int64_t n = in->len;
    int64_t parts = (int64_t)nworkers * 4;
    if (parts > n) parts = n;
    if (parts < 1) return 0;
    gpu_job *jobs = calloc((size_t)parts, sizeof(gpu_job));
    aur_task **tasks = calloc((size_t)parts, sizeof(aur_task *));
    for (int64_t i = 0; i < parts; i++) {
        jobs[i] = (gpu_job){s, closure, in->data, out, n * i / parts, n * (i + 1) / parts, 0, in2 ? in2->data : NULL};
        tasks[i] = aur_task_new(gpu_job_body, 0, K_INT);
        tasks[i]->data = &jobs[i];
        aur_task_start(tasks[i]);
    }
    for (int64_t i = 0; i < parts; i++) {
        aur_await(tasks[i]);
        if (partials) partials[i] = jobs[i].result;
        aur_release(tasks[i]);
    }
    free(jobs);
    free(tasks);
    if (gpu_debug())
        fprintf(stderr, "aurela gpu: %s %lld elem a CPU-n (%lld szeletben)\n", s->op == 0 ? "map" : s->op == 2 ? "zip" : "reduce",
                (long long)n, (long long)parts);
    return parts;
}

typedef struct gpu_call {
    const aur_gpu_site *site;
    aur_list *list;
    aur_list *list2; /* zip: a második lista */
    void *closure;
    const aur_type *out_type;
    int64_t init;
} gpu_call;

/* A bool lista bájtos (3.6), a GPU-út 8 bájtos mintákkal dolgozik: a határon kiszélesítjük
 * (a fajtát a hívási hely leírója adja, nem a lista típusa). A lista tulajdonjoga átszáll. */
static aur_list *gpu_szelesit(aur_list *l) {
    if (l && aur_inline_lista(l)) {
        /* a lapos rekordlista a GPU-úton rekordmutatók listájaként megy (gpu_bemenet így olvassa) */
        aur_list *d = aur_lista_dobozol(l);
        aur_release(l);
        return d;
    }
    if (!l || !aur_bool_lista(l)) return l;
    aur_list *w = aur_list_new(&aur_list_int_type, l->len);
    for (int64_t i = 0; i < l->len; i++) w->data[i] = aur_le(l, i);
    w->len = l->len;
    aur_release(l);
    return w;
}

static int64_t gpu_map_body(aur_task *t) {
    gpu_call *c = t->data;
    int64_t n = c->list->len;
    /* bool eredménynél előbb 8 bájtos mintákba, a végén bájtos listába */
    int bool_ki = c->out_type->field_kinds[0] == K_BOOL;
    aur_list *out = aur_list_new(bool_ki ? &aur_list_int_type : c->out_type, n);
    out->len = n;
    if (!gpu_run(c->site, c->list, c->list2, c->closure, out->data, 0, 0))
        cpu_parallel(c->site, c->list, c->list2, c->closure, out->data, NULL);
    if (bool_ki) {
        aur_list *b = aur_list_new(c->out_type, n);
        for (int64_t i = 0; i < n; i++) aur_le_ir(b, i, out->data[i]);
        b->len = n;
        aur_release(out);
        out = b;
    }
    aur_release(c->list);
    if (c->list2) aur_release(c->list2);
    aur_release(c->closure);
    free(c);
    return (int64_t)(intptr_t)out;
}

static int64_t gpu_reduce_body(aur_task *t) {
    gpu_call *c = t->data;
    int64_t n = c->list->len;
    comb_fn comb = (comb_fn)c->site->comb;
    int64_t acc = c->init;
    if (n > 0) {
        /* GPU: minden munkaelem egy szeletet összesít (legfeljebb ~4096 részeredmény) */
        int64_t chunk = (n + 4095) / 4096;
        if (chunk < 64) chunk = 64;
        int64_t m = (n + chunk - 1) / chunk;
        int64_t *partials = malloc((size_t)(m > (int64_t)nworkers * 4 ? m : (int64_t)nworkers * 4) * 8);
        int64_t count = m;
        if (!gpu_run(c->site, c->list, NULL, c->closure, partials, chunk, m))
            count = cpu_parallel(c->site, c->list, NULL, c->closure, NULL, partials);
        for (int64_t i = 0; i < count; i++) acc = comb(c->closure, acc, partials[i]);
        free(partials);
    }
    aur_release(c->list);
    aur_release(c->closure);
    free(c);
    return acc;
}

/* gpu.map(xs, f): Task[[U]] – a lista és a closure tulajdonjoga a feladatra száll */
void *aur_gpu_map(const aur_gpu_site *s, void *list, void *closure, const aur_type *out_type) {
    gpu_call *c = xmalloc(sizeof(gpu_call));
    *c = (gpu_call){s, gpu_szelesit(list), NULL, closure, out_type, 0};
    aur_task *t = aur_task_new(gpu_map_body, 0, K_OBJ);
    t->data = c;
    aur_task_start(t);
    return t;
}

/* gpu.zip(xs, ys, f): Task[[U]] – elemenként f(xs[i], ys[i]); a két lista hossza egyezzen */
void *aur_gpu_zip(const aur_gpu_site *s, void *list, void *list2, void *closure, const aur_type *out_type, int64_t sor) {
    int64_t n1 = ((aur_list *)list)->len, n2 = ((aur_list *)list2)->len;
    if (n1 != n2) {
        char uz[160];
        snprintf(uz, sizeof uz, "gpu.zip: a két lista hossza különbözik (%lld és %lld)", (long long)n1, (long long)n2);
        aur_fail(sor, uz);
    }
    gpu_call *c = xmalloc(sizeof(gpu_call));
    *c = (gpu_call){s, gpu_szelesit(list), gpu_szelesit(list2), closure, out_type, 0};
    aur_task *t = aur_task_new(gpu_map_body, 0, K_OBJ);
    t->data = c;
    aur_task_start(t);
    return t;
}

/* gpu.reduce(xs, kezdo, f): Task[T] – az eredmény f(kezdo, f(...)) alakban áll össze,
 * ezért f legyen asszociatív (pl. +, *, min, max) */
void *aur_gpu_reduce(const aur_gpu_site *s, void *list, int64_t init, void *closure) {
    gpu_call *c = xmalloc(sizeof(gpu_call));
    *c = (gpu_call){s, gpu_szelesit(list), NULL, closure, NULL, init};
    aur_task *t = aur_task_new(gpu_reduce_body, 0, s->elem_kind);
    t->data = c;
    aur_task_start(t);
    return t;
}

int64_t aur_gpu_elerheto(void) {
    pthread_mutex_lock(&G.mu);
    int ok = gpu_init_locked();
    pthread_mutex_unlock(&G.mu);
    return ok;
}

/* gpu.eszkoz(): a GPU neve (fp64 nélkül jelezve), vagy "CPU" */
void *aur_gpu_eszkoz(void) {
    pthread_mutex_lock(&G.mu);
    int ok = gpu_init_locked();
    char buf2[320];
    if (ok) snprintf(buf2, sizeof buf2, "%s%s", G.name, G.fp64 ? "" : " (64 bites float nélkül)");
    else snprintf(buf2, sizeof buf2, "CPU (nincs elérhető GPU)");
    pthread_mutex_unlock(&G.mu);
    return str_new(buf2, (int64_t)strlen(buf2));
}

