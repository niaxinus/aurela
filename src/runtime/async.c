/*
 * Az Aurela futtatókörnyezete – async réteg: feladatok, ütemező, időzítők, belépési pont.
 */
#include "aurela_rt.h"

/* ==================================================================================
 * Feladatok és ütemező
 * ================================================================================== */

static const aur_type aur_task_type = {AUR_TASK, "Task", 0, NULL, NULL};

typedef struct timer {
    int64_t deadline;  /* ns, monoton óra */
    aur_task *future;  /* teljesítendő feladat (ido.var), vagy NULL */
    void *callback;    /* futtatandó closure (ido.utana), vagy NULL */
    struct timer *next;
} timer;

enum { ACT_NONE, ACT_WAIT, ACT_FINISHED };

typedef struct worker {
    aur_ctx sched_ctx;
    aur_task *current;
    int action;
    aur_task *action_target;
} worker;

static pthread_key_t worker_key;
static pthread_mutex_t sched_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sched_cv;
static aur_task *rq_head, *rq_tail;
static timer *timers;
static int64_t alive;     /* befejezetlen feladatok + függő időzítők */
static int idle_workers, shutting_down;
static struct jel_varo *jel_varok; /* a jelzésre váró feladatok (sched_mu alatt) */
int nworkers;        /* a szálak felső korlátja (AURELA_SZALAK vagy a magok száma) */
int prog_argc;       /* a parancssor: az io réteg olvassa (io.argumentumok) */
char **prog_argv;
/* Lusta szálkészlet: induláskor csak a főszál ütemez; további szál akkor indul, amikor egy
 * feladat sorba kerül és nincs szabad szál (legfeljebb nworkers). Így a rövid életű, egyszálú
 * programok nem fizetik meg a szálak indítását. */
static int spawned = 1, pool_ready;
static pthread_t *pool_threads;   /* növekvő tömb (a blokkoló hívások miatt nworkers fölé is nőhet) */
static worker **pool_workers;     /* egyenként foglalva: a szál a saját worker-ére mutat */
static int pool_cap;
/* blokkoló rendszerhívásban (waitpid, terminálolvasás …) álló munkaszálak: ezek nem számítanak a
 * korlátba, különben egymagos gépen egy várakozó héj minden más feladatot kiéheztetne */
static int blokkolt;
static void spawn_worker_locked(void);
static int64_t start_ns;

#define TASK_STACK (1 << 20)        /* 1 MB (csak a ténylegesen használt rész foglal memóriát) */
#define MAIN_STACK (64 << 20)

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* A szál ütemezője; a pthread_getspecific minden híváskor újra lekérdeződik, mert a
 * feladat await után másik szálon folytatódhat. */
static worker *cur_worker(void) { return pthread_getspecific(worker_key); }

static void csatorna_destroy(aur_obj *o);
static const aur_type aur_csatorna_type = {AUR_TASK, "Csatorna", 0, NULL, NULL};

static void task_destroy(aur_obj *o) {
    if (o->type == &aur_csatorna_type) {
        csatorna_destroy(o);
        return;
    }
    aur_task *t = (aur_task *)o;
    if (t->done && t->result_kind == K_OBJ) aur_release((void *)(intptr_t)t->result);
    /* a sosem elindult halasztott feladat argumentumai: a törzs nem vette át őket */
    if (t->halasztott)
        for (int64_t i = 0; i < t->nargs && i < 64; i++)
            if (t->halaszt_maszk & ((int64_t)1 << i)) aur_release((void *)(intptr_t)t->args[i]);
    free(t->args);
    free(t->zar_mely);
    pthread_mutex_destroy(&t->mu);
}

void *aur_task_new(task_body body, int64_t nargs, int64_t result_kind) {
    aur_task *t = aur_alloc(&aur_task_type, sizeof(aur_task));
    memset((char *)t + sizeof(aur_obj), 0, sizeof(aur_task) - sizeof(aur_obj));
    t->body = body;
    t->result_kind = result_kind;
    t->nargs = nargs;
    t->args = nargs ? calloc((size_t)nargs, 8) : NULL;
    pthread_mutex_init(&t->mu, NULL);
    return t;
}

int64_t *aur_task_arg(void *t, int64_t i) { return &((aur_task *)t)->args[i]; }

static void enqueue_locked(aur_task *t) {
    t->next = NULL;
    if (rq_tail) rq_tail->next = t;
    else rq_head = t;
    rq_tail = t;
    if (idle_workers == 0) spawn_worker_locked();
    pthread_cond_signal(&sched_cv);
}

static void enqueue(aur_task *t) {
    pthread_mutex_lock(&sched_mu);
    enqueue_locked(t);
    pthread_mutex_unlock(&sched_mu);
}

static void start_locked(aur_task *t) {
    aur_retain(t); /* az ütemező saját hivatkozása, a befejezésig */
    alive++;
    enqueue_locked(t);
}

/* Feladat indítása: bekerül a futási sorba. */
void aur_task_start(void *t) {
    pthread_mutex_lock(&sched_mu);
    start_locked(t);
    pthread_mutex_unlock(&sched_mu);
}

/* Az eredmény beállítása és a várakozók felébresztése. Az ütemezőzárat nem tarthatja a hívó. */
static aur_task *complete_take_waiters(aur_task *t, int64_t result) {
    pthread_mutex_lock(&t->mu);
    t->result = result;
    __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
    aur_task *w = t->waiters;
    t->waiters = NULL;
    pthread_mutex_unlock(&t->mu);
    return w;
}

static void complete(aur_task *t, int64_t result) {
    aur_task *w = complete_take_waiters(t, result);
    while (w) {
        aur_task *next = w->next;
        enqueue(w);
        w = next;
    }
}

static void complete_locked_sched(aur_task *t, int64_t result) {
    aur_task *w = complete_take_waiters(t, result);
    while (w) {
        aur_task *next = w->next;
        enqueue_locked(w);
        w = next;
    }
}

#if defined(AUR_SAJAT_KONTEXTUS) || !defined(__GLIBC__)
/* Saját kontextusváltás (x86-64, System V): a hívott által megőrzendő regiszterek és a
 * lebegőpontos vezérlőszavak a régi veremre kerülnek, majd a veremmutató cserélődik. */
__asm__(
    ".text\n"
    ".globl aur_ctx_swap\n"
    ".hidden aur_ctx_swap\n"
    ".type aur_ctx_swap,@function\n"
    "aur_ctx_swap:\n"
    "    pushq %rbp\n"
    "    pushq %rbx\n"
    "    pushq %r12\n"
    "    pushq %r13\n"
    "    pushq %r14\n"
    "    pushq %r15\n"
    "    subq $8, %rsp\n"
    "    stmxcsr (%rsp)\n"
    "    fnstcw 4(%rsp)\n"
    "    movq %rsp, (%rdi)\n"
    "    movq (%rsi), %rsp\n"
    "    ldmxcsr (%rsp)\n"
    "    fldcw 4(%rsp)\n"
    "    addq $8, %rsp\n"
    "    popq %r15\n"
    "    popq %r14\n"
    "    popq %r13\n"
    "    popq %r12\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    ret\n"
    ".size aur_ctx_swap, .-aur_ctx_swap\n");

/* Új verem előkészítése úgy, hogy az első aur_ctx_swap az `entry` függvénybe „térjen vissza”. */
void aur_ctx_make(aur_ctx *c, void *stack, size_t size, void (*entry)(void)) {
    uint64_t *p = (uint64_t *)(((uintptr_t)stack + size) & ~(uintptr_t)15);
    *--p = 0;                          /* az entry látszólagos visszatérési címe (sosem tér vissza) */
    *--p = (uint64_t)(uintptr_t)entry; /* ide ugrik a ret */
    for (int i = 0; i < 6; i++) *--p = 0; /* rbp, rbx, r12–r15 */
    *--p = 0x1F80ull | (0x037Full << 32); /* alapértelmezett MXCSR és x87 vezérlőszó */
    c->sp = p;
}
#endif

/* ---- védett feladatok (rendszer.vedett) ---- */

void aur_state_unlock(int64_t m);

/* a rendszer.vedett(...) hívás: a frissen létrehozott, még el nem indított feladat megjelölése */
void aur_task_vedett(void *p, int64_t mod) {
    aur_task *t = p;
    t->vedett = 1;
    t->vedett_mod = (int)mod;
    t->result_kind = K_OBJ; /* az eredmény mindig T! objektum */
}

/* az aur_fail horga: védett feladatban a hibaüzenet eltárolása és visszaugrás a feladat elejére */
static void vedett_hiba(int64_t line, const char *msg) {
    worker *w = cur_worker();
    if (!w || !w->current || !w->current->vedett) return;
    aur_task *t = w->current;
    char uzenet[700];
    if (line > 0) snprintf(uzenet, sizeof uzenet, "futásidejű hiba (%lld. sor): %s", (long long)line, msg);
    else snprintf(uzenet, sizeof uzenet, "futásidejű hiba: %s", msg);
    free(t->vedett_uzenet);
    t->vedett_uzenet = strdup(uzenet);
    longjmp(t->vedett_pont, 1);
}

static const aur_type *vedett_tipus(int mod) {
    switch (mod) {
    case 3: return &aur_result_float_type;
    case 4: return &aur_result_bool_type;
    case 5: return &aur_result_obj_type;
    default: return &aur_result_int_type;
    }
}

/* A védett feladat törzse: sikeres befejezésnél az eredmény T!-ba csomagolva, futásidejű
 * hibánál hibaérték. A hiba helyén lefoglalt, még el nem engedett objektumok elvesznek
 * (ritka eset, a program ettől helyesen fut tovább); a tartott állapotzár felszabadul. */
static void zarak_eldob(aur_task *t);

void (*aur_vedett_hook)(aur_task *t, int hiba);

static int64_t vedett_futtat(aur_task *t) {
    if (aur_vedett_hook) aur_vedett_hook(t, 0);
    if (setjmp(t->vedett_pont) == 0) {
        int64_t r = t->body(t);
        if (t->vedett_mod == 0) return r;
        if (t->vedett_mod == 1) r = 0;
        return (int64_t)(intptr_t)aur_result_ok(vedett_tipus(t->vedett_mod), r);
    }
    /* ide a vedett_hiba ugrik vissza; a feladat közben másik szálra is kerülhetett */
    aur_task *akt = cur_worker()->current;
    zarak_eldob(akt);
    if (aur_vedett_hook) aur_vedett_hook(akt, 1);
    void *e = result_err_cstr(&aur_result_int_type, akt->vedett_uzenet ? akt->vedett_uzenet : "futásidejű hiba");
    free(akt->vedett_uzenet);
    akt->vedett_uzenet = NULL;
    return (int64_t)(intptr_t)e;
}

static void task_trampoline(void) {
    aur_task *t = cur_worker()->current;
    int64_t result = t->vedett ? vedett_futtat(t) : t->body(t);
    t = cur_worker()->current;
    complete(t, result);
    worker *w = cur_worker(); /* lehet, hogy már másik szálon vagyunk */
    w->action = ACT_FINISHED;
    aur_ctx_swap(&w->current->ctx, &w->sched_ctx); /* ide már nem tér vissza */
}

/* Az állapotzár mélysége a futó feladatban. */
/* ---- modulonkénti állapotzár ----
 * Minden modulnak saját zárja van (a modulváltozóihoz); egy függvény a modulja zárját a törzse
 * idejére fogja (feladaton belül újra belépve). Holtpontmentesség: a zárak a modulsorszám
 * szerint csökkenő sorrendben vehetők fel (egy modul az általa importált, kisebb sorszámú
 * modulokat hívja). Sorrenden kívüli igénynél (pl. visszahívás egy magasabb modulba) a feladat
 * elengedi a nála lévő zárakat, és sorrendben veszi fel újra őket. Az await mindet elengedi. */

extern const int64_t aur_zarszam; /* a modulzárak száma (a kódgenerátortól) */
static pthread_mutex_t *modul_mu;
static int64_t zarszam;
static pthread_once_t zar_egyszer = PTHREAD_ONCE_INIT;

static void zarak_inditasa(void) {
    zarszam = aur_zarszam > 0 ? aur_zarszam : 1;
    modul_mu = xmalloc(sizeof(pthread_mutex_t) * (size_t)zarszam);
    for (int64_t i = 0; i < zarszam; i++) pthread_mutex_init(&modul_mu[i], NULL);
}

static int64_t *melysegek(aur_task *t) {
    pthread_once(&zar_egyszer, zarak_inditasa);
    if (!t->zar_mely) {
        t->zar_mely = calloc((size_t)zarszam, sizeof(int64_t));
        if (!t->zar_mely) aur_fail(0, "elfogyott a memória");
    }
    return t->zar_mely;
}

void aur_state_lock(int64_t m) {
    aur_task *t = cur_worker()->current;
    int64_t *d = melysegek(t);
    if (d[m]++ > 0) return;
    int sorrenden_kivul = 0;
    for (int64_t k = 0; k < m; k++)
        if (d[k] > 0) {
            sorrenden_kivul = 1;
            break;
        }
    if (!sorrenden_kivul) {
        pthread_mutex_lock(&modul_mu[m]);
        return;
    }
    for (int64_t k = 0; k < zarszam; k++)
        if (k != m && d[k] > 0) pthread_mutex_unlock(&modul_mu[k]);
    for (int64_t k = zarszam - 1; k >= 0; k--)
        if (d[k] > 0) pthread_mutex_lock(&modul_mu[k]);
}

void aur_state_unlock(int64_t m) {
    int64_t *d = melysegek(cur_worker()->current);
    if (--d[m] == 0) pthread_mutex_unlock(&modul_mu[m]);
}

/* a feladat összes zárjának elengedése (a mélységek megmaradnak) / visszavétele sorrendben */
static void zarak_elenged(aur_task *t) {
    if (!t->zar_mely) return;
    for (int64_t k = 0; k < zarszam; k++)
        if (t->zar_mely[k] > 0) pthread_mutex_unlock(&modul_mu[k]);
}

static void zarak_visszavesz(aur_task *t) {
    if (!t->zar_mely) return;
    for (int64_t k = zarszam - 1; k >= 0; k--)
        if (t->zar_mely[k] > 0) pthread_mutex_lock(&modul_mu[k]);
}

/* védett feladat hibájánál: minden zár felszabadul */
static void zarak_eldob(aur_task *t) {
    zarak_elenged(t);
    if (t->zar_mely) memset(t->zar_mely, 0, sizeof(int64_t) * (size_t)zarszam);
}

/* await: megvárja a feladat eredményét. Ha még nincs kész, a futó feladat felfüggesztődik
 * (az állapotzárat közben elengedi), és a szál más feladatot futtat. */
int64_t aur_await(void *p) {
    aur_task *t = p;
    if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) return t->result;
    /* halasztott indítás (std::launch::deferred): az első várakozó indítja el */
    if (__atomic_load_n(&t->halasztott, __ATOMIC_ACQUIRE) && __atomic_exchange_n(&t->halasztott, 0, __ATOMIC_ACQ_REL))
        aur_task_start(t);
    worker *w = cur_worker();
    aur_task *self = w->current;
    zarak_elenged(self);
    /* a várakozóként való bejegyzés a szál ütemezőjében történik, a váltás után –
     * így nem ébreszthet fel senki egy még futó feladatot */
    w->action = ACT_WAIT;
    w->action_target = t;
    aur_ctx_swap(&self->ctx, &w->sched_ctx);
    zarak_visszavesz(self);
    return t->result;
}

static void run_task(worker *w, aur_task *t) {
    if (!t->stack) {
        t->stack_size = t->body == NULL ? 0 : (t->lock_depth == -1 ? MAIN_STACK : TASK_STACK);
        t->lock_depth = 0;
        long page = sysconf(_SC_PAGESIZE);
        t->stack = mmap(NULL, t->stack_size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
        if (t->stack == MAP_FAILED) aur_fail(0, "nem foglalható verem a feladatnak");
        mprotect(t->stack, (size_t)page, PROT_NONE); /* védőlap: veremtúlcsordulás → összeomlás */
        aur_ctx_make(&t->ctx, t->stack, t->stack_size, task_trampoline);
    }
    w->current = t;
    w->action = ACT_NONE;
    aur_ctx_swap(&w->sched_ctx, &t->ctx);
    w->current = NULL;
    if (w->action == ACT_WAIT) {
        aur_task *target = w->action_target;
        pthread_mutex_lock(&target->mu);
        if (target->done) {
            pthread_mutex_unlock(&target->mu);
            enqueue(t);
        } else {
            t->next = target->waiters;
            target->waiters = t;
            pthread_mutex_unlock(&target->mu);
        }
    } else if (w->action == ACT_FINISHED) {
        munmap(t->stack, t->stack_size);
        t->stack = NULL;
        pthread_mutex_lock(&sched_mu);
        if (--alive == 0) pthread_cond_broadcast(&sched_cv);
        pthread_mutex_unlock(&sched_mu);
        aur_release(t); /* az ütemező hivatkozása */
    }
}

static int64_t callback_body(aur_task *t) {
    void *cb = t->data;
    void (*fp)(void *) = *(void (**)(void *))((char *)cb + 16);
    fp(cb);
    aur_release(cb);
    return 0;
}

/* Lejárt időzítők kezelése (ütemezőzár alatt). */
static void fire_timers_locked(void) {
    int64_t now = now_ns();
    while (timers && timers->deadline <= now) {
        timer *tm = timers;
        timers = tm->next;
        alive--;
        if (tm->future) {
            complete_locked_sched(tm->future, 0);
            aur_release(tm->future);
        } else {
            aur_task *t = aur_task_new(callback_body, 0, K_INT);
            t->data = tm->callback;
            start_locked(t);
            aur_release(t);
        }
        free(tm);
    }
}

static aur_task *next_task(void) {
    pthread_mutex_lock(&sched_mu);
    for (;;) {
        fire_timers_locked();
        if (rq_head) {
            aur_task *t = rq_head;
            rq_head = t->next;
            if (!rq_head) rq_tail = NULL;
            pthread_mutex_unlock(&sched_mu);
            return t;
        }
        if (alive == 0 || shutting_down) {
            shutting_down = 1;
            pthread_cond_broadcast(&sched_cv);
            pthread_mutex_unlock(&sched_mu);
            return NULL;
        }
        idle_workers++;
        if (idle_workers == spawned && !timers && !jel_varok) {
            fflush(stdout);
            fprintf(stderr, "futásidejű hiba: holtpont – minden feladat egy soha be nem fejeződő feladatra vár\n");
            exit(1);
        }
        if (timers) {
            int64_t d = timers->deadline;
            struct timespec ts = {(time_t)(d / 1000000000), (long)(d % 1000000000)};
            pthread_cond_timedwait(&sched_cv, &sched_mu, &ts);
        } else {
            pthread_cond_wait(&sched_cv, &sched_mu);
        }
        idle_workers--;
    }
}

static void *worker_main(void *arg) {
    worker *w = arg;
    pthread_setspecific(worker_key, w);
    aur_task *t;
    while ((t = next_task())) run_task(w, t);
    return NULL;
}

/* ---- jelzések (rendszer.jelzes) ----
 * A jelzéskezelő csak egy bájtot ír egy csőbe (ez jelzéskezelőben biztonságos); egy figyelőszál
 * onnan olvas, és teljesíti a jelzésre váró feladatokat. Ha senki nem vár, a jelzés függőben marad,
 * és a következő rendszer.jelzes hívás azonnal megkapja. A váró feladat külső eseménynek számít
 * (mint az időzítő), így a program addig fut, és nem minősül holtpontnak. */

typedef struct jel_varo {
    aur_task *t;
    uint64_t maszk;
    struct jel_varo *kov;
} jel_varo;

static int jel_cso[2] = {-1, -1};
static pthread_once_t jel_egyszer = PTHREAD_ONCE_INIT;
static int64_t jel_fuggo[65]; /* sched_mu alatt */

static void jel_kezelo(int jel) {
    int e = errno;
    unsigned char c = (unsigned char)jel;
    ssize_t r = write(jel_cso[1], &c, 1);
    (void)r;
    errno = e;
}

static void *jel_figyelo(void *arg) {
    (void)arg;
    for (;;) {
        unsigned char c;
        ssize_t n = read(jel_cso[0], &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return NULL;
        pthread_mutex_lock(&sched_mu);
        int kezelt = 0;
        jel_varo **pp = &jel_varok;
        while (*pp) {
            jel_varo *v = *pp;
            if (c < 64 && (v->maszk & (1ull << c))) {
                /* minden várakozó megkapja, aki erre a jelzésre vár */
                *pp = v->kov;
                complete_locked_sched(v->t, c);
                alive--;
                aur_release(v->t);
                free(v);
                kezelt = 1;
            } else {
                pp = &v->kov;
            }
        }
        if (!kezelt && c < 65) jel_fuggo[c]++;
        pthread_cond_broadcast(&sched_cv);
        pthread_mutex_unlock(&sched_mu);
    }
}

static void jel_inditas(void) {
    if (pipe2(jel_cso, O_CLOEXEC) != 0) aur_fail(0, "nem hozható létre a jelzéscső");
    pthread_t sz;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&sz, &a, jel_figyelo, NULL) != 0) aur_fail(0, "nem indítható a jelzésfigyelő szál");
    pthread_attr_destroy(&a);
}

/* rendszer.jelzes(jelek): Task[int] – a felsorolt jelzések közül az elsőként érkező száma */
void *aur_rendszer_jelzes(aur_list *jelek) {
    pthread_once(&jel_egyszer, jel_inditas);
    uint64_t maszk = 0;
    for (int64_t i = 0; i < jelek->len; i++) {
        int64_t j = jelek->data[i];
        if (j < 1 || j > 63 || j == SIGKILL || j == SIGSTOP) {
            char msg[100];
            snprintf(msg, sizeof msg, "rendszer.jelzes: a(z) %lld nem figyelhető jelzés", (long long)j);
            aur_fail(0, msg);
        }
        maszk |= 1ull << j;
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = jel_kezelo;
        sa.sa_flags = SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction((int)j, &sa, NULL);
    }
    aur_task *t = aur_task_new(NULL, 0, K_INT);
    pthread_mutex_lock(&sched_mu);
    for (int j = 1; j < 64; j++) {
        if ((maszk & (1ull << j)) && jel_fuggo[j] > 0) {
            jel_fuggo[j]--;
            complete_locked_sched(t, j);
            pthread_mutex_unlock(&sched_mu);
            return t;
        }
    }
    jel_varo *v = xmalloc(sizeof(jel_varo));
    aur_retain(t); /* a várakozólista hivatkozása */
    v->t = t;
    v->maszk = maszk;
    v->kov = jel_varok;
    jel_varok = v;
    alive++;
    pthread_mutex_unlock(&sched_mu);
    return t;
}

static void spawn_worker_locked(void) {
    if (!pool_ready || shutting_down || spawned - blokkolt >= nworkers) return;
    if (spawned == pool_cap) {
        int uj = pool_cap * 2;
        pthread_t *t = realloc(pool_threads, sizeof(pthread_t) * (size_t)uj);
        worker **w = realloc(pool_workers, sizeof(worker *) * (size_t)uj);
        if (!t || !w) return;
        pool_threads = t;
        pool_workers = w;
        pool_cap = uj;
    }
    worker *w = calloc(1, sizeof(worker));
    if (!w) return;
    if (pthread_create(&pool_threads[spawned], NULL, worker_main, w) == 0) {
        pool_workers[spawned] = w;
        spawned++;
    } else {
        free(w);
    }
}

/* Blokkoló rendszerhívás előtt és után (az io réteg hívja): amíg a szál blokkol, helyette új
 * munkaszál indulhat, ha van futásra kész feladat. */
void aur_blokkol_kezd(void) {
    pthread_mutex_lock(&sched_mu);
    blokkolt++;
    if (rq_head && idle_workers == 0) spawn_worker_locked();
    pthread_mutex_unlock(&sched_mu);
}

void aur_blokkol_vege(void) {
    pthread_mutex_lock(&sched_mu);
    blokkolt--;
    pthread_mutex_unlock(&sched_mu);
}

static void add_timer(int64_t ms, aur_task *future, void *callback) {
    timer *tm = xmalloc(sizeof(timer));
    tm->deadline = now_ns() + (ms > 0 ? ms : 0) * 1000000;
    tm->future = future;
    tm->callback = callback;
    pthread_mutex_lock(&sched_mu);
    timer **pp = &timers;
    while (*pp && (*pp)->deadline <= tm->deadline) pp = &(*pp)->next;
    tm->next = *pp;
    *pp = tm;
    alive++;
    pthread_cond_broadcast(&sched_cv);
    pthread_mutex_unlock(&sched_mu);
}

/* ---- beépített aszinkron szolgáltatások ---- */

/* ido.var(ms): ms ezredmásodperc múlva teljesülő feladat */
void *aur_ido_var(int64_t ms) {
    aur_task *t = aur_task_new(NULL, 0, K_INT);
    aur_retain(t); /* az időzítő hivatkozása */
    add_timer(ms, t, NULL);
    return t;
}

/* ido.utana(ms, cb): a closure (tulajdonjoggal átadva) ms múlva lefut egy új feladatban */
void aur_ido_utana(int64_t ms, void *callback) { add_timer(ms, NULL, callback); }

/* ---- C++-szerű feladatkezelés (3.5): async(:halasztott, …), t.wait(), t.wait_for(ms), t.kesz() ---- */

/* async(:halasztott, f, …): a feladat elkészül, de nem indul el (és nem tartja életben a
 * programot); az első aur_await (get / wait / await / ido.mind) indítja */
void aur_task_halaszt(void *p, int64_t maszk) {
    aur_task *t = p;
    t->halaszt_maszk = maszk; /* az objektum-argumentumok: el nem indult feladatnál elengedendők */
    t->halasztott = 1;
}

/* t.wait(): megvárja a feladatot, az eredményt nem veszi át */
void aur_task_var(void *p) { (void)aur_await(p); }

/* t.kesz(): elkészült-e (nem blokkol; a halasztott, el nem indított feladat nincs kész) */
int64_t aur_task_kesz(void *p) { return __atomic_load_n(&((aur_task *)p)->done, __ATOMIC_ACQUIRE) != 0; }

/* a wait_for figyelője: megvárja a feladatot, majd teljesíti a kapcsolót */
static int64_t figyelo_body(aur_task *self) {
    aur_task *cel = (aur_task *)self->args[0];
    aur_task *kapcsolo = (aur_task *)self->args[1];
    (void)aur_await(cel);
    complete(kapcsolo, 1);
    aur_release(cel);
    aur_release(kapcsolo);
    return 0;
}

/* t.wait_for(ms): legfeljebb ms ezredmásodpercig vár; igaz, ha a feladat elkészült. Egy külső
 * kapcsoló-feladatra vár, amelyet a figyelő (a feladat végén) vagy az időzítő teljesít – amelyik
 * előbb. A halasztott, el nem indított feladatot nem indítja el (mint a C++ future_status::deferred). */
int64_t aur_task_var_ig(void *p, int64_t ms) {
    aur_task *t = p;
    if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) return 1;
    if (__atomic_load_n(&t->halasztott, __ATOMIC_ACQUIRE)) return 0;
    if (ms <= 0) return 0;
    aur_task *kapcsolo = aur_task_new(NULL, 0, K_INT);
    aur_task *f = aur_task_new(figyelo_body, 2, K_INT);
    aur_retain(t);
    aur_retain(kapcsolo);
    f->args[0] = (int64_t)t;
    f->args[1] = (int64_t)kapcsolo;
    aur_retain(kapcsolo); /* az időzítő hivatkozása */
    add_timer(ms, kapcsolo, NULL);
    aur_task_start(f);
    aur_release(f);
    (void)aur_await(kapcsolo);
    aur_release(kapcsolo);
    return __atomic_load_n(&t->done, __ATOMIC_ACQUIRE) != 0;
}

/* ---- csatornák ----
 * Korlátos sor a feladatok között: a kuld feladata akkor teljesül, ha az érték bekerült (vagy egy
 * várakozó fogadó megkapta), a fogad feladata, ha jött érték. A lezárt és kiürült csatornán a
 * fogad hibaértéket ad ("a csatorna lezárult"), a lezárt csatornába küldés futásidejű hiba.
 * Az elemek 64 bites mintaként tárolódnak (objektumnál saját hivatkozással). */

typedef struct cs_varo {
    aur_task *t;          /* a várakozó feladat jövője */
    int64_t ertek;        /* küldőnél a küldött érték */
    struct cs_varo *kov;
} cs_varo;

typedef struct {
    aur_obj h;
    pthread_mutex_t mu;
    int64_t kap, fej, db, fajta;
    int64_t *puffer;
    int lezarva;
    cs_varo *fogadok, *fogadok_vege;
    cs_varo *kuldok, *kuldok_vege;
} aur_csatorna;

static void cs_sorba(cs_varo **fej, cs_varo **vege, cs_varo *v) {
    v->kov = NULL;
    if (*vege) (*vege)->kov = v;
    else *fej = v;
    *vege = v;
}

static cs_varo *cs_sorbol(cs_varo **fej, cs_varo **vege) {
    cs_varo *v = *fej;
    if (v) {
        *fej = v->kov;
        if (!*fej) *vege = NULL;
    }
    return v;
}

static void csatorna_destroy(aur_obj *o) {
    aur_csatorna *c = (aur_csatorna *)o;
    for (int64_t i = 0; i < c->db; i++)
        if (c->fajta == K_OBJ) aur_release((void *)(intptr_t)c->puffer[(c->fej + i) % c->kap]);
    for (cs_varo *v = c->kuldok; v;) {
        cs_varo *k = v->kov;
        if (c->fajta == K_OBJ) aur_release((void *)(intptr_t)v->ertek);
        aur_release(v->t);
        free(v);
        v = k;
    }
    for (cs_varo *v = c->fogadok; v;) {
        cs_varo *k = v->kov;
        aur_release(v->t);
        free(v);
        v = k;
    }
    free(c->puffer);
    pthread_mutex_destroy(&c->mu);
}

static const aur_type *cs_eredmeny_tipus(int64_t fajta) {
    switch (fajta) {
    case K_FLOAT: return &aur_result_float_type;
    case K_BOOL: return &aur_result_bool_type;
    case K_OBJ: return &aur_result_obj_type;
    case K_F32: return &aur_result_f32_type;
    case K_U64: return &aur_result_u64_type;
    default: return &aur_result_int_type;
    }
}

/* csatorna(kapacitás): az elemek fajtája a kódgenerátortól jön */
void *aur_csatorna_uj(int64_t kap, int64_t fajta) {
    if (kap < 1) kap = 1;
    aur_csatorna *c = aur_alloc(&aur_csatorna_type, sizeof(aur_csatorna));
    memset((char *)c + sizeof(aur_obj), 0, sizeof(aur_csatorna) - sizeof(aur_obj));
    pthread_mutex_init(&c->mu, NULL);
    c->kap = kap;
    c->fajta = fajta;
    c->puffer = xmalloc(sizeof(int64_t) * (size_t)kap);
    return c;
}

static void *kesz_feladat(int64_t fajta, int64_t ertek) {
    aur_task *t = aur_task_new(NULL, 0, fajta);
    complete(t, ertek);
    return t;
}

/* cs.kuld(x): Task – teljesül, ha az érték a csatornába került */
void *aur_csatorna_kuld(aur_csatorna *c, int64_t ertek, int64_t line) {
    if (c->fajta == K_OBJ) aur_retain((void *)(intptr_t)ertek);
    pthread_mutex_lock(&c->mu);
    if (c->lezarva) {
        pthread_mutex_unlock(&c->mu);
        aur_fail(line, "lezárt csatornába küldés");
    }
    cs_varo *f = cs_sorbol(&c->fogadok, &c->fogadok_vege);
    if (f) {
        /* egy várakozó fogadó közvetlenül kapja meg (a hivatkozás átszáll az eredményre) */
        pthread_mutex_unlock(&c->mu);
        complete(f->t, (int64_t)(intptr_t)aur_result_ok(cs_eredmeny_tipus(c->fajta), ertek));
        aur_release(f->t);
        free(f);
        return kesz_feladat(K_INT, 0);
    }
    if (c->db < c->kap) {
        c->puffer[(c->fej + c->db) % c->kap] = ertek;
        c->db++;
        pthread_mutex_unlock(&c->mu);
        return kesz_feladat(K_INT, 0);
    }
    /* tele: a küldő vár, amíg egy fogadó helyet csinál */
    aur_task *t = aur_task_new(NULL, 0, K_INT);
    cs_varo *v = xmalloc(sizeof(cs_varo));
    aur_retain(t);
    v->t = t;
    v->ertek = ertek;
    cs_sorba(&c->kuldok, &c->kuldok_vege, v);
    pthread_mutex_unlock(&c->mu);
    return t;
}

/* cs.fogad(): Task[T!] – a következő érték; lezárt és üres csatornán hiba */
void *aur_csatorna_fogad(aur_csatorna *c) {
    pthread_mutex_lock(&c->mu);
    if (c->db > 0) {
        int64_t ertek = c->puffer[c->fej];
        c->fej = (c->fej + 1) % c->kap;
        c->db--;
        /* egy várakozó küldő értéke a felszabadult helyre kerül */
        cs_varo *k = cs_sorbol(&c->kuldok, &c->kuldok_vege);
        if (k) {
            c->puffer[(c->fej + c->db) % c->kap] = k->ertek;
            c->db++;
        }
        pthread_mutex_unlock(&c->mu);
        if (k) {
            complete(k->t, 0);
            aur_release(k->t);
            free(k);
        }
        return kesz_feladat(K_OBJ, (int64_t)(intptr_t)aur_result_ok(cs_eredmeny_tipus(c->fajta), ertek));
    }
    if (c->lezarva) {
        pthread_mutex_unlock(&c->mu);
        return kesz_feladat(K_OBJ, (int64_t)(intptr_t)result_err_cstr(cs_eredmeny_tipus(c->fajta), "a csatorna lezárult"));
    }
    aur_task *t = aur_task_new(NULL, 0, K_OBJ);
    cs_varo *v = xmalloc(sizeof(cs_varo));
    aur_retain(t);
    v->t = t;
    v->ertek = 0;
    cs_sorba(&c->fogadok, &c->fogadok_vege, v);
    pthread_mutex_unlock(&c->mu);
    return t;
}

/* cs.lezar(): több küldés nem lehet; a várakozó fogadók hibaértéket kapnak */
void aur_csatorna_lezar(aur_csatorna *c) {
    pthread_mutex_lock(&c->mu);
    c->lezarva = 1;
    cs_varo *f = c->fogadok;
    c->fogadok = c->fogadok_vege = NULL;
    pthread_mutex_unlock(&c->mu);
    while (f) {
        cs_varo *k = f->kov;
        complete(f->t, (int64_t)(intptr_t)result_err_cstr(cs_eredmeny_tipus(c->fajta), "a csatorna lezárult"));
        aur_release(f->t);
        free(f);
        f = k;
    }
}

/* a csatornában váró értékek száma */
int64_t aur_csatorna_hossz(aur_csatorna *c) {
    pthread_mutex_lock(&c->mu);
    int64_t n = c->db;
    pthread_mutex_unlock(&c->mu);
    return n;
}

/* ido.most(): a program indulása óta eltelt ezredmásodpercek */
int64_t aur_ido_most(void) { return (now_ns() - start_ns) / 1000000; }

static int64_t all_body(aur_task *t) {
    aur_list *tasks = t->data;
    const aur_type *out_type = (const aur_type *)(intptr_t)t->args[0];
    aur_list *out = aur_list_new(out_type, tasks->len);
    for (int64_t i = 0; i < tasks->len; i++) {
        int64_t r = aur_await((void *)(intptr_t)tasks->data[i]);
        if (out_type->field_kinds[0] == K_OBJ) aur_retain((void *)(intptr_t)r);
        aur_list_push(out, r);
    }
    aur_release(tasks);
    return (int64_t)(intptr_t)out;
}

/* ido.mind(feladatok): az összes eredménye listaként (a lista tulajdonjogával) */
void *aur_ido_mind(void *tasks, const aur_type *out_type) {
    aur_task *t = aur_task_new(all_body, 1, K_OBJ);
    t->data = tasks;
    t->args[0] = (int64_t)(intptr_t)out_type;
    aur_task_start(t);
    return t;
}

/* ---- belépési pont ---- */

extern void aur_user_main(void);

static int64_t main_body(aur_task *t) {
    (void)t;
    aur_user_main();
    return 0;
}

int main(int argc, char **argv) {
    prog_argc = argc;
    prog_argv = argv;
    aur_task_destroy_hook = task_destroy;
    aur_fail_hook = vedett_hiba;
    atexit(aur_report);
    setlocale(LC_CTYPE, "C.UTF-8"); /* nagybetus / kisbetus az ékezetes betűkre is */
    start_ns = now_ns();
    pthread_key_create(&worker_key, NULL);
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&sched_cv, &attr);

    const char *env = getenv("AURELA_SZALAK");
    long n = env ? atol(env) : sysconf(_SC_NPROCESSORS_ONLN);
    nworkers = n < 1 ? 1 : (int)n;

    aur_task *m = aur_task_new(main_body, 0, K_INT);
    m->lock_depth = -1; /* jelzés a run_task-nak: nagyobb verem a main-nek */
    aur_task_start(m);
    aur_release(m);

    pool_cap = nworkers < 4 ? 4 : nworkers;
    pool_threads = calloc((size_t)pool_cap, sizeof(pthread_t));
    pool_workers = calloc((size_t)pool_cap, sizeof(worker *));
    worker *fo = calloc(1, sizeof(worker));
    if (!pool_threads || !pool_workers || !fo) aur_fail(0, "elfogyott a memória");
    pool_workers[0] = fo;
    pthread_mutex_lock(&sched_mu);
    pool_ready = 1; /* a main feladat már a sorban van: azt a főszál viszi */
    pthread_mutex_unlock(&sched_mu);
    /* az első munkás saját szálon fut (nem a folyamat főszálán): a glibc így a nagy, rövid életű
     * foglalásokat (listák) egy szálarénából adja, mint a többi munkásnál */
    pthread_t elso;
    if (pthread_create(&elso, NULL, worker_main, fo) == 0) pthread_join(elso, NULL);
    else worker_main(fo);
    /* leállás után új szál már nem indul, a spawned végleges */
    pthread_mutex_lock(&sched_mu);
    int started = spawned;
    pthread_mutex_unlock(&sched_mu);
    for (int i = 1; i < started; i++) pthread_join(pool_threads[i], NULL);
    for (int i = 0; i < started; i++) free(pool_workers[i]);
    free(pool_threads);
    free(pool_workers);
    fflush(stdout);
    return 0;
}
