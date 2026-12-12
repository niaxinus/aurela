/*
 * Az Aurela futtatókörnyezete – io réteg: fájlok, szabványos bemenet, külső programok, parancssor.
 */
#include "aurela_rt.h"
#include <sys/resource.h>
#include <sys/syscall.h>

/* A rendszerhibák oka magyarul (a gyakoriak); a többi a libc szövegével. */
static const char *hibaok(int e) {
    switch (e) {
    case ENOENT: return "nincs ilyen fájl vagy könyvtár";
    case EACCES: return "hozzáférés megtagadva";
    case EPERM: return "a művelet nem engedélyezett";
    case EEXIST: return "már létezik";
    case ENOTDIR: return "nem könyvtár";
    case EISDIR: return "könyvtár";
    case ENOTEMPTY: return "a könyvtár nem üres";
    case EBUSY: return "az erőforrás foglalt";
    case EINVAL: return "érvénytelen argumentum";
    case ENOMEM: return "elfogyott a memória";
    case ENOSPC: return "nincs több hely az eszközön";
    case EROFS: return "csak olvasható fájlrendszer";
    case EXDEV: return "más fájlrendszeren van";
    case ENOEXEC: return "nem futtatható formátum";
    case ENOTTY: return "nem terminál";
    case ENODEV: return "nincs ilyen eszköz";
    case ELOOP: return "túl sok szimbolikus hivatkozás";
    case ENAMETOOLONG: return "túl hosszú név";
    case EMFILE: case ENFILE: return "túl sok megnyitott fájl";
    case ECHILD: return "nincs ilyen gyermekfolyamat";
    case ESRCH: return "nincs ilyen folyamat";
    default: return strerror(e);
    }
}

/* ---- átirányítás: `kif > "f"`, `kif >> "f"`, `kif < "f"`, `kif 2> "f"`, `kif 2>> "f"` ----
 * Mint a bash-ban: az utasítás idejére a leíró (0, 1, 2) a fájlra mutat (dup2), így a print, az
 * io.* és az indított külső programok is oda írnak / onnan olvasnak. A régi leíró másolata egy
 * veremben vár; a kódgenerátor az utasítás végén, a return / try kilépéskor, a vedett pedig
 * futásidejű hiba után állítja vissza. Folyamatszintű: a közben futó többi feladat is látja.
 * A `<` a stdin FILE pufferét nem bántja: a sorolvasás egy külön FILE-ból megy (atir_be). */
typedef struct {
    int fd;
    int mentett;      /* a régi leíró másolata (-1: zárva volt) */
    FILE *be_elozo;   /* fd 0-nál: az előző bemeneti FILE */
} atir_elem;

static atir_elem *atir_verem;
static int64_t atir_db, atir_kap;
static pthread_mutex_t atir_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *atir_be; /* a legbelső `<` fájlja; NULL: a valódi stdin */

static FILE *bemenet(void) {
    FILE *f = __atomic_load_n(&atir_be, __ATOMIC_ACQUIRE);
    return f ? f : stdin;
}

static void atir_urit(int fd) {
    if (fd == 1) fflush(stdout);
    else if (fd == 2) fflush(stderr);
}

/* zárolva hívandó */
static void atir_vissza_zarolt(int64_t mely) {
    while (atir_db > mely) {
        atir_elem *e = &atir_verem[--atir_db];
        atir_urit(e->fd);
        if (e->fd == 0) {
            FILE *f = atir_be;
            __atomic_store_n(&atir_be, e->be_elozo, __ATOMIC_RELEASE);
            if (f) fclose(f);
        }
        if (e->mentett >= 0) {
            dup2(e->mentett, e->fd);
            close(e->mentett);
        } else {
            close(e->fd);
        }
    }
}

static void atir_vedett(aur_task *t, int hiba) {
    pthread_mutex_lock(&atir_mu);
    if (hiba) atir_vissza_zarolt(t->atir_mely);
    else t->atir_mely = atir_db;
    pthread_mutex_unlock(&atir_mu);
}

/* Az átirányítás kezdete; az eredmény az előtte érvényes mélység (ide kell visszaállítani). */
int64_t aur_io_atiranyit(int64_t fd, aur_str *ut, int64_t hozzafuz, int64_t line) {
    int flags = fd == 0 ? O_RDONLY : O_WRONLY | O_CREAT | (hozzafuz ? O_APPEND : O_TRUNC);
    pthread_mutex_lock(&atir_mu);
    aur_vedett_hook = atir_vedett;
    int64_t mely = atir_db;
    int f = open(ut->data, flags | O_CLOEXEC, 0666);
    if (f < 0) {
        int e = errno;
        pthread_mutex_unlock(&atir_mu);
        char uzenet[4096 + 128];
        snprintf(uzenet, sizeof uzenet, "az átirányítás nem sikerült: %.4096s: %s", ut->data, hibaok(e));
        aur_fail(line, uzenet);
    }
    if (atir_db == atir_kap) {
        atir_kap = atir_kap ? atir_kap * 2 : 8;
        atir_verem = realloc(atir_verem, sizeof(atir_elem) * (size_t)atir_kap);
        if (!atir_verem) aur_fail(line, "elfogyott a memória");
    }
    atir_urit((int)fd);
    atir_elem *el = &atir_verem[atir_db++];
    el->fd = (int)fd;
    el->mentett = fcntl((int)fd, F_DUPFD_CLOEXEC, 10);
    el->be_elozo = atir_be;
    dup2(f, (int)fd); /* a cél leírója öröklődik (külső programok), a másolat nem */
    if (fd == 0) {
        FILE *uj = fdopen(f, "r");
        if (!uj) close(f);
        __atomic_store_n(&atir_be, uj, __ATOMIC_RELEASE);
    } else {
        close(f);
    }
    pthread_mutex_unlock(&atir_mu);
    return mely;
}

/* Az átirányítások visszaállítása a megadott mélységig (az utasítás végén). */
void aur_io_atiranyit_vissza(int64_t mely) {
    pthread_mutex_lock(&atir_mu);
    atir_vissza_zarolt(mely);
    pthread_mutex_unlock(&atir_mu);
}

static int64_t read_line_body(aur_task *t) {
    (void)t;
    char *line = NULL;
    size_t cap = 0;
    aur_blokkol_kezd();
    ssize_t n = getline(&line, &cap, bemenet());
    aur_blokkol_vege();
    if (n < 0) n = 0; /* fájl vége: üres szöveg */
    if (n > 0 && line[n - 1] == '\n') n--;
    if (n > 0 && line[n - 1] == '\r') n--;
    aur_str *s = str_new(line ? line : "", n);
    free(line);
    return (int64_t)(intptr_t)s;
}

/* io.sor(): egy sor a standard bemenetről (sorvége nélkül; fájl végén üres szöveg) */
void *aur_io_sor(void) {
    aur_task *t = aur_task_new(read_line_body, 0, K_OBJ);
    aur_task_start(t);
    return t;
}

static int64_t file_read_body(aur_task *t) {
    aur_str *path = t->data;
    FILE *f = fopen(path->data, "rb");
    void *result;
    if (!f) {
        char msg[600];
        snprintf(msg, sizeof msg, "nem olvasható a fájl: %.400s (%s)", path->data, hibaok(errno));
        result = result_err_cstr(&aur_result_obj_type, msg);
    } else {
        buf b = {0};
        char chunk[65536];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf_add(&b, chunk, (int64_t)n);
        fclose(f);
        result = aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)buf_to_str(&b));
    }
    aur_release(path);
    return (int64_t)(intptr_t)result;
}

/* fajl.olvas(utvonal): a fájl teljes tartalma (string!) */
void *aur_fajl_olvas(void *path) {
    aur_task *t = aur_task_new(file_read_body, 0, K_OBJ);
    t->data = path;
    aur_task_start(t);
    return t;
}

static int64_t file_write_body(aur_task *t) {
    aur_str *path = t->data;
    aur_str *text = (aur_str *)(intptr_t)t->args[0];
    FILE *f = fopen(path->data, "wb");
    int ok = f && fwrite(text->data, 1, (size_t)text->len, f) == (size_t)text->len;
    int err = errno;
    if (f && fclose(f) != 0) ok = 0;
    void *result;
    if (ok) {
        result = aur_result_ok(&aur_result_int_type, 0);
    } else {
        char msg[600];
        snprintf(msg, sizeof msg, "nem írható a fájl: %.400s (%s)", path->data, hibaok(err));
        result = result_err_cstr(&aur_result_int_type, msg);
    }
    aur_release(path);
    aur_release(text);
    return (int64_t)(intptr_t)result;
}

/* fajl.ir(utvonal, szoveg): a fájl felülírása (!) */
void *aur_fajl_ir(void *path, void *text) {
    aur_task *t = aur_task_new(file_write_body, 1, K_OBJ);
    t->data = path;
    t->args[0] = (int64_t)(intptr_t)text;
    aur_task_start(t);
    return t;
}

static int64_t file_read_bytes_body(aur_task *t) {
    aur_str *path = t->data;
    FILE *f = fopen(path->data, "rb");
    void *result;
    if (!f) {
        char msg[600];
        snprintf(msg, sizeof msg, "nem olvasható a fájl: %.400s (%s)", path->data, hibaok(errno));
        result = result_err_cstr(&aur_result_obj_type, msg);
    } else {
        aur_list *out = aur_list_new(&aur_list_int_type, 0);
        unsigned char chunk[65536];
        size_t n;
        while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) {
            if (out->len + (int64_t)n > out->cap) {
                int64_t cap = out->cap ? out->cap : 65536;
                while (cap < out->len + (int64_t)n) cap *= 2;
                int64_t *data = realloc(out->data, (size_t)cap * 8);
                if (!data) aur_fail(0, "elfogyott a memória");
                out->data = data;
                out->cap = cap;
            }
            for (size_t i = 0; i < n; i++) out->data[out->len++] = chunk[i];
        }
        int bad = ferror(f);
        fclose(f);
        if (bad) {
            aur_release(out);
            char msg[600];
            snprintf(msg, sizeof msg, "olvasási hiba: %.400s", path->data);
            result = result_err_cstr(&aur_result_obj_type, msg);
        } else {
            result = aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)out);
        }
    }
    aur_release(path);
    return (int64_t)(intptr_t)result;
}

/* fajl.olvas_bajtok(utvonal): a fájl bájtjai [int]-ként (0..255) */
void *aur_fajl_olvas_bajtok(void *path) {
    aur_task *t = aur_task_new(file_read_bytes_body, 0, K_OBJ);
    t->data = path;
    aur_task_start(t);
    return t;
}

static int64_t file_write_bytes_body(aur_task *t) {
    aur_str *path = t->data;
    aur_list *bytes = (aur_list *)(intptr_t)t->args[0];
    void *result = NULL;
    for (int64_t i = 0; i < bytes->len; i++) {
        if (bytes->data[i] < 0 || bytes->data[i] > 255) {
            char msg[200];
            snprintf(msg, sizeof msg, "nem bájt érték a(z) %lld. helyen: %lld (0..255 lehet)",
                     (long long)i, (long long)bytes->data[i]);
            result = result_err_cstr(&aur_result_int_type, msg);
            break;
        }
    }
    if (!result) {
        FILE *f = fopen(path->data, "wb");
        int ok = f != NULL;
        unsigned char chunk[65536];
        for (int64_t i = 0; ok && i < bytes->len;) {
            size_t n = 0;
            while (n < sizeof chunk && i < bytes->len) chunk[n++] = (unsigned char)bytes->data[i++];
            ok = fwrite(chunk, 1, n, f) == n;
        }
        int err = errno;
        if (f && fclose(f) != 0) ok = 0;
        if (ok) {
            result = aur_result_ok(&aur_result_int_type, 0);
        } else {
            char msg[600];
            snprintf(msg, sizeof msg, "nem írható a fájl: %.400s (%s)", path->data, hibaok(err));
            result = result_err_cstr(&aur_result_int_type, msg);
        }
    }
    aur_release(path);
    aur_release(bytes);
    return (int64_t)(intptr_t)result;
}

/* fajl.ir_bajtok(utvonal, bajtok): a fájl felülírása a megadott bájtokkal (!) */
void *aur_fajl_ir_bajtok(void *path, void *bytes) {
    aur_task *t = aur_task_new(file_write_bytes_body, 1, K_OBJ);
    t->data = path;
    t->args[0] = (int64_t)(intptr_t)bytes;
    aur_task_start(t);
    return t;
}

/* fajl.letezik(utvonal) */
int64_t aur_fajl_letezik(void *path) {
    int64_t r = access(((aur_str *)path)->data, F_OK) == 0;
    aur_release(path);
    return r;
}

/* ==================================================================================
 * rendszer: külső programok indítása (háttérben vagy megvárva), kimenetük beolvasása
 * ================================================================================== */

extern char **environ;

enum { PROC_HATTER, PROC_OROKOLT, PROC_CSO, PROC_FAJL };

/* Az aurela által indított, még be nem gyűjtött folyamatok. A rendszer.begyujt() ezeket nem
 * veszi el (azokat a rendszer.fut / futtat / kimenet gyűjti be), csak az árva, örökölt
 * gyermekeket – PID 1-ként ilyen minden folyamat, amelynek a szülője kilépett. */
static pthread_mutex_t sajat_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t *sajat;
static int sajat_db, sajat_kap;

static void sajat_hozzaad(pid_t p) {
    pthread_mutex_lock(&sajat_mu);
    if (sajat_db == sajat_kap) {
        sajat_kap = sajat_kap ? sajat_kap * 2 : 16;
        sajat = realloc(sajat, sizeof(pid_t) * (size_t)sajat_kap);
        if (!sajat) aur_fail(0, "elfogyott a memória");
    }
    sajat[sajat_db++] = p;
    pthread_mutex_unlock(&sajat_mu);
}

static void sajat_torol(pid_t p) {
    pthread_mutex_lock(&sajat_mu);
    for (int i = 0; i < sajat_db; i++)
        if (sajat[i] == p) {
            sajat[i] = sajat[--sajat_db];
            break;
        }
    pthread_mutex_unlock(&sajat_mu);
}

static int sajat_e(pid_t p) {
    pthread_mutex_lock(&sajat_mu);
    int van = 0;
    for (int i = 0; i < sajat_db && !van; i++) van = sajat[i] == p;
    pthread_mutex_unlock(&sajat_mu);
    return van;
}

/* Elindítja a programot (a PATH-ban is keres). PROC_HATTER: a be- és kimenet /dev/null;
 * PROC_OROKOLT: a program termináljával; PROC_CSO: a kimenete az *out_fd csőbe megy.
 * Siker esetén 0, különben az errno-érték. A stringek tulajdonjoga a hívónál marad. */
/* PROC_FAJL: a bemenet /dev/null, a kimenet és a hibakimenet a `kimenet` fájl (hozzáfűzve) */
static const char *spawn_kimenet;

static int proc_spawn(aur_str *prog, aur_list *args, int mode, pid_t *pid, int *out_fd) {
    fflush(stdout);
    char **argv = malloc(sizeof(char *) * (size_t)(args->len + 2));
    if (!argv) aur_fail(0, "elfogyott a memória");
    argv[0] = prog->data;
    for (int64_t i = 0; i < args->len; i++) argv[i + 1] = ((aur_str *)(intptr_t)args->data[i])->data;
    argv[args->len + 1] = NULL;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    int pipefd[2] = {-1, -1};
    if (mode == PROC_HATTER) {
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, 1, 2);
    } else if (mode == PROC_FAJL) {
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 1, spawn_kimenet, O_WRONLY | O_CREAT | O_APPEND | O_NOCTTY, 0644);
        posix_spawn_file_actions_adddup2(&fa, 1, 2);
    } else if (mode == PROC_CSO) {
        if (pipe2(pipefd, O_CLOEXEC) != 0) {
            int e = errno;
            posix_spawn_file_actions_destroy(&fa);
            free(argv);
            return e;
        }
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    }
    /* a nyilvántartásba a zár alatt kerül, hogy egy közben futó begyujt ne vehesse el */
    pthread_mutex_lock(&sajat_mu);
    int rc = posix_spawnp(pid, prog->data, &fa, NULL, argv, environ);
    pthread_mutex_unlock(&sajat_mu);
    if (rc == 0) sajat_hozzaad(*pid);
    posix_spawn_file_actions_destroy(&fa);
    free(argv);
    if (mode == PROC_CSO) {
        close(pipefd[1]);
        if (rc == 0) *out_fd = pipefd[0];
        else close(pipefd[0]);
    }
    return rc;
}

static void *spawn_error(const aur_type *t, aur_str *prog, int err) {
    char msg[600];
    snprintf(msg, sizeof msg, "nem indítható: %.400s (%s)", prog->data, hibaok(err));
    return result_err_cstr(t, msg);
}

/* kilépési kód: rendes kilépésnél a kód, jelzésnél 128 + a jelzés száma */
static int64_t proc_wait(pid_t pid) {
    int st = 0;
    aur_blokkol_kezd();
    int r;
    while ((r = waitpid(pid, &st, 0)) < 0 && errno == EINTR) {
    }
    aur_blokkol_vege();
    sajat_torol(pid);
    if (r < 0) return -1;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return -1;
}

/* rendszer.indit(program, argumentumok): háttérfolyamat, az eredmény a folyamat azonosítója (int!) */
void *aur_rendszer_indit(void *prog, void *args) {
    pid_t pid;
    int rc = proc_spawn(prog, args, PROC_HATTER, &pid, NULL);
    void *result = rc == 0 ? aur_result_ok(&aur_result_int_type, (int64_t)pid)
                           : spawn_error(&aur_result_int_type, prog, rc);
    aur_release(prog);
    aur_release(args);
    return result;
}

/* rendszer.var_ra(pid): megvárja a rendszer.indit-tal indított folyamat végét; a kilépési kód
 * (jelzésnél 128 + a jelzés száma, ismeretlen folyamatnál -1) */
int64_t aur_rendszer_var_ra(int64_t pid) { return pid > 0 ? proc_wait((pid_t)pid) : -1; }

/* rendszer.indit_kimenettel(program, argumentumok, kimenet): háttérfolyamat, amelynek a kimenete
 * és hibakimenete a megadott fájlba megy (pl. /dev/console vagy egy naplófájl) */
void *aur_rendszer_indit_kimenettel(aur_str *prog, aur_list *args, aur_str *kimenet) {
    pid_t pid;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    spawn_kimenet = kimenet->data;
    int rc = proc_spawn(prog, args, PROC_FAJL, &pid, NULL);
    pthread_mutex_unlock(&mu);
    return rc == 0 ? aur_result_ok(&aur_result_int_type, (int64_t)pid) : spawn_error(&aur_result_int_type, prog, rc);
}

/* rendszer.fut(pid): fut-e még a folyamat (a befejeződöttet begyűjti) */
int64_t aur_rendszer_fut(int64_t pid) {
    if (pid <= 0) return 0;
    int st;
    pid_t r = waitpid((pid_t)pid, &st, WNOHANG);
    if (r == 0) return 1;
    if (r == (pid_t)pid) {
        sajat_torol((pid_t)pid);
        return 0;
    }
    return kill((pid_t)pid, 0) == 0; /* nem saját gyermekfolyamat */
}

/* rendszer.leallit(pid): SIGTERM, legfeljebb 2 mp múlva SIGKILL; true, ha futott */
int64_t aur_rendszer_leallit(int64_t pid) {
    if (pid <= 0) return 0; /* 0 vagy negatív: folyamatcsoport lenne – tilos */
    if (kill((pid_t)pid, SIGTERM) != 0) return 0;
    int st;
    aur_blokkol_kezd();
    for (int i = 0; i < 200; i++) {
        pid_t r = waitpid((pid_t)pid, &st, WNOHANG);
        if (r == (pid_t)pid || (r < 0 && errno == ECHILD)) {
            aur_blokkol_vege();
            sajat_torol((pid_t)pid);
            return 1;
        }
        struct timespec ts = {0, 10 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
    kill((pid_t)pid, SIGKILL);
    waitpid((pid_t)pid, &st, 0);
    aur_blokkol_vege();
    sajat_torol((pid_t)pid);
    return 1;
}

static int64_t proc_run_body(aur_task *t) {
    aur_str *prog = t->data;
    aur_list *args = (aur_list *)(intptr_t)t->args[0];
    pid_t pid;
    int rc = proc_spawn(prog, args, PROC_OROKOLT, &pid, NULL);
    void *result = rc == 0 ? aur_result_ok(&aur_result_int_type, proc_wait(pid))
                           : spawn_error(&aur_result_int_type, prog, rc);
    aur_release(prog);
    aur_release(args);
    return (int64_t)(intptr_t)result;
}

/* rendszer.futtat(program, argumentumok): lefuttatja és megvárja; a kilépési kód (Task[int!]) */
void *aur_rendszer_futtat(void *prog, void *args) {
    aur_task *t = aur_task_new(proc_run_body, 1, K_OBJ);
    t->data = prog;
    t->args[0] = (int64_t)(intptr_t)args;
    aur_task_start(t);
    return t;
}

static int64_t proc_output_body(aur_task *t) {
    aur_str *prog = t->data;
    aur_list *args = (aur_list *)(intptr_t)t->args[0];
    pid_t pid;
    int fd = -1;
    void *result;
    int rc = proc_spawn(prog, args, PROC_CSO, &pid, &fd);
    if (rc != 0) {
        result = spawn_error(&aur_result_obj_type, prog, rc);
    } else {
        buf b = {0};
        char chunk[65536];
        aur_blokkol_kezd();
        for (;;) {
            ssize_t n = read(fd, chunk, sizeof chunk);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            buf_add(&b, chunk, (int64_t)n);
        }
        close(fd);
        aur_blokkol_vege();
        int64_t code = proc_wait(pid);
        aur_str *out = buf_to_str(&b);
        if (code == 0) {
            result = aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)out);
        } else {
            aur_release(out);
            char msg[600];
            snprintf(msg, sizeof msg, "%.400s: kilépési kód %lld", prog->data, (long long)code);
            result = result_err_cstr(&aur_result_obj_type, msg);
        }
    }
    aur_release(prog);
    aur_release(args);
    return (int64_t)(intptr_t)result;
}

/* rendszer.kimenet(program, argumentumok): a program szabványos kimenete (Task[string!]) */
void *aur_rendszer_kimenet(void *prog, void *args) {
    aur_task *t = aur_task_new(proc_output_body, 1, K_OBJ);
    t->data = prog;
    t->args[0] = (int64_t)(intptr_t)args;
    aur_task_start(t);
    return t;
}

/* ---- rendszerfüggvények (a typeck.rs rendszer_fn táblázata; az argumentumok kölcsönzöttek) ---- */

static void *semmi_ok(void) { return aur_result_ok(&aur_result_int_type, 0); }

/* hibaüzenet az errno-ból: "<művelet>: <útvonal> (<ok>)" */
static void *semmi_hiba(const char *mit, const char *ut) {
    char msg[700];
    if (ut) snprintf(msg, sizeof msg, "%s: %.400s (%s)", mit, ut, hibaok(errno));
    else snprintf(msg, sizeof msg, "%s (%s)", mit, hibaok(errno));
    return result_err_cstr(&aur_result_int_type, msg);
}

static void *semmi(int rc, const char *mit, const char *ut) { return rc == 0 ? semmi_ok() : semmi_hiba(mit, ut); }

static aur_str *cstr(const char *s) { return str_new(s, (int64_t)strlen(s)); }

/* rendszer.csatol(forras, cel, tipus, opciok): mount(2); az opciók a fájlrendszernek szólnak
 * (pl. "mode=755"), a "ro" előtag csak olvasható csatolást kér */
void *aur_rendszer_csatol(aur_str *forras, aur_str *cel, aur_str *tipus, aur_str *opciok) {
    unsigned long jelzok = 0;
    const char *adat = opciok->data;
    if (strncmp(adat, "ro", 2) == 0 && (adat[2] == 0 || adat[2] == ',')) {
        jelzok |= MS_RDONLY;
        adat += adat[2] ? 3 : 2;
    }
    int rc = mount(forras->data, cel->data, tipus->data, jelzok, *adat ? adat : NULL);
    return semmi(rc, "nem csatolható", cel->data);
}

/* rendszer.modul_betolt(út, paraméterek): kernelmodul betöltése (a .ko.zst / .ko.xz tömörített
 * modult a kernel maga bontja ki); a már betöltött modul nem hiba */
void *aur_rendszer_modul_betolt(aur_str *ut, aur_str *param) {
    int fd = open(ut->data, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return semmi_hiba("nem nyitható meg a kernelmodul", ut->data);
    int rc = (int)syscall(SYS_finit_module, fd, param->data, 4 /* MODULE_INIT_COMPRESSED_FILE */);
    if (rc != 0 && errno == EINVAL) rc = (int)syscall(SYS_finit_module, fd, param->data, 0);
    int e = errno;
    close(fd);
    if (rc != 0 && e == EEXIST) rc = 0;
    errno = e;
    return semmi(rc, "a kernelmodul nem tölthető be", ut->data);
}

/* ---- nyers elérés eltolással (blokkeszköz vagy képfájl) ---- */

/* fajl.meret(út): a fájl vagy a blokkeszköz mérete bájtban */
void *aur_fajl_meret(aur_str *ut) {
    int fd = open(ut->data, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return semmi_hiba("nem nyitható meg", ut->data);
    off_t n = lseek(fd, 0, SEEK_END);
    int e = errno;
    close(fd);
    errno = e;
    if (n < 0) return semmi_hiba("a méret nem kérdezhető le", ut->data);
    return aur_result_ok(&aur_result_int_type, (int64_t)n);
}

/* fajl.ir_helyre(út, eltolás, bájtok): írás a megadott helyre (a fájl nem rövidül), majd fsync */
void *aur_fajl_ir_helyre(aur_str *ut, int64_t eltolas, aur_bajtok *b) {
    int fd = open(ut->data, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return semmi_hiba("nem nyitható meg írásra", ut->data);
    int64_t kesz = 0;
    aur_blokkol_kezd();
    while (kesz < b->len) {
        ssize_t n = pwrite(fd, b->data + kesz, (size_t)(b->len - kesz), (off_t)(eltolas + kesz));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        kesz += n;
    }
    int rc = kesz == b->len ? fsync(fd) : -1;
    aur_blokkol_vege();
    int e = errno;
    close(fd);
    errno = e;
    return semmi(rc, "nem írható", ut->data);
}

/* fajl.olvas_helyrol(út, eltolás, n): legfeljebb n bájt a megadott helyről */
void *aur_fajl_olvas_helyrol(aur_str *ut, int64_t eltolas, int64_t n) {
    if (n < 0) n = 0;
    int fd = open(ut->data, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return semmi_hiba("nem nyitható meg", ut->data);
    uint8_t *p = xmalloc((size_t)(n ? n : 1));
    int64_t kesz = 0;
    aur_blokkol_kezd();
    while (kesz < n) {
        ssize_t k = pread(fd, p + kesz, (size_t)(n - kesz), (off_t)(eltolas + kesz));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        kesz += k;
    }
    aur_blokkol_vege();
    close(fd);
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, p, kesz);
    free(p);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)b);
}

/* fajl.letrehoz_meret(út, n): n bájtos (ritka) képfájl létrehozása / átméretezése */
void *aur_fajl_letrehoz_meret(aur_str *ut, int64_t n) {
    int fd = open(ut->data, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return semmi_hiba("nem hozható létre", ut->data);
    int rc = ftruncate(fd, (off_t)n);
    int e = errno;
    close(fd);
    errno = e;
    return semmi(rc, "nem méretezhető át", ut->data);
}

/* rendszer.veletlen_bajtok(n): kriptográfiai minőségű véletlen bájtok (getrandom) */
void *aur_rendszer_veletlen_bajtok(int64_t n) {
    if (n < 0) aur_fail(0, "rendszer.veletlen_bajtok: negatív méret");
    uint8_t *p = xmalloc((size_t)(n ? n : 1));
    int64_t kesz = 0;
    while (kesz < n) {
        long r = syscall(SYS_getrandom, p + kesz, (size_t)(n - kesz), 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            aur_fail(0, "a kernel nem ad véletlen bájtokat (getrandom)");
        }
        kesz += r;
    }
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, p, n);
    free(p);
    return b;
}

void *aur_rendszer_lecsatol(aur_str *cel) { return semmi(umount(cel->data), "nem csatolható le", cel->data); }

static void *gep_allapot(int cmd) {
    fflush(stdout);
    fflush(stderr);
    sync();
    reboot(cmd);
    return semmi_hiba(cmd == RB_POWER_OFF ? "a gép nem kapcsolható ki" : "a gép nem indítható újra", NULL);
}

void *aur_rendszer_kikapcsol(void) { return gep_allapot(RB_POWER_OFF); }
void *aur_rendszer_ujraindit(void) { return gep_allapot(RB_AUTOBOOT); }

/* A /proc-ból: a saját, zombi állapotú gyermekfolyamatok közül egy, amely nincs a nyilvántartásban
 * (0, ha nincs ilyen, vagy a /proc nincs csatolva). */
static pid_t arva_zombi(void) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    pid_t en = getpid(), talalt = 0;
    struct dirent *e;
    while (!talalt && (e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        char ut[64], sor[512];
        snprintf(ut, sizeof ut, "/proc/%s/stat", e->d_name);
        FILE *f = fopen(ut, "r");
        if (!f) continue;
        size_t n = fread(sor, 1, sizeof sor - 1, f);
        fclose(f);
        sor[n] = 0;
        /* "pid (név) állapot szülő ..." – a név zárójelek között bármit tartalmazhat */
        char *z = strrchr(sor, ')');
        char allapot;
        int szulo;
        if (!z || sscanf(z + 1, " %c %d", &allapot, &szulo) != 2) continue;
        pid_t p = (pid_t)atoi(e->d_name);
        if (allapot == 'Z' && szulo == en && !sajat_e(p)) talalt = p;
    }
    closedir(d);
    return talalt;
}

/* rendszer.begyujt(): a befejeződött árva gyermekfolyamatok begyűjtése (nem vár); az azonosítóik.
 * A futtatókörnyezet saját folyamatait (indit / futtat / kimenet) nem veszi el. */
void *aur_rendszer_begyujt(void) {
    aur_list *out = aur_list_new(&aur_list_int_type, 0);
    for (;;) {
        siginfo_t si;
        memset(&si, 0, sizeof si);
        /* előbb csak megnézzük, ki fejeződött be (WNOWAIT), hogy a saját folyamatot ne vegyük el */
        if (waitid(P_ALL, 0, &si, WEXITED | WNOHANG | WNOWAIT) != 0 || si.si_pid == 0) break;
        pid_t p = si.si_pid;
        if (sajat_e(p)) {
            /* a saját áll elöl: a mögötte lévő árvákat a /proc alapján keressük meg */
            p = arva_zombi();
            if (p == 0) break;
        }
        int st;
        if (waitpid(p, &st, WNOHANG) != p) break;
        aur_list_push(out, (int64_t)p);
    }
    return out;
}

int64_t aur_rendszer_pid(void) { return (int64_t)getpid(); }
int64_t aur_rendszer_felhasznalo(void) { return (int64_t)getuid(); }

/* rendszer.kornyezet(nev): a környezeti változó értéke, vagy üres szöveg */
void *aur_rendszer_kornyezet(aur_str *nev) {
    const char *v = getenv(nev->data);
    return cstr(v ? v : "");
}

void *aur_rendszer_kornyezet_beallit(aur_str *nev, aur_str *ertek) {
    return semmi(setenv(nev->data, ertek->data, 1), "nem állítható be a környezeti változó", nev->data);
}

void *aur_rendszer_gepnev(void) {
    char nev[256] = {0};
    if (gethostname(nev, sizeof nev - 1) != 0) nev[0] = 0;
    return cstr(nev);
}

void *aur_rendszer_gepnev_beallit(aur_str *nev) {
    return semmi(sethostname(nev->data, (size_t)nev->len), "nem állítható be a gépnév", nev->data);
}

void *aur_rendszer_munkakonyvtar(void) {
    char *ut = getcwd(NULL, 0);
    aur_str *s = cstr(ut ? ut : "");
    free(ut);
    return s;
}

void *aur_rendszer_konyvtarba(aur_str *ut) { return semmi(chdir(ut->data), "nem lehet belépni", ut->data); }

static int nev_hasonlit(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* fajl.lista(ut): a könyvtár bejegyzései ábécérendben, a "." és ".." nélkül ([string]!) */
void *aur_fajl_lista(aur_str *ut) {
    DIR *d = opendir(ut->data);
    if (!d) {
        char msg[700];
        snprintf(msg, sizeof msg, "nem olvasható a könyvtár: %.400s (%s)", ut->data, hibaok(errno));
        return result_err_cstr(&aur_result_obj_type, msg);
    }
    char **nevek = NULL;
    size_t db = 0, kap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        if (db == kap) {
            kap = kap ? kap * 2 : 32;
            nevek = realloc(nevek, sizeof(char *) * kap);
            if (!nevek) aur_fail(0, "elfogyott a memória");
        }
        nevek[db++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(nevek, db, sizeof(char *), nev_hasonlit);
    aur_list *out = aur_list_new(&aur_list_obj_type, (int64_t)db);
    for (size_t i = 0; i < db; i++) {
        aur_list_push(out, (int64_t)(intptr_t)cstr(nevek[i]));
        free(nevek[i]);
    }
    free(nevek);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)out);
}

int64_t aur_fajl_konyvtar_e(aur_str *ut) {
    struct stat st;
    return stat(ut->data, &st) == 0 && S_ISDIR(st.st_mode);
}

/* fajl.uj_konyvtar(ut): a könyvtár és a hiányzó szülői létrehozása (0755); ha már van, nem hiba */
void *aur_fajl_uj_konyvtar(aur_str *ut) {
    char *p = strdup(ut->data);
    if (!p) aur_fail(0, "elfogyott a memória");
    int rc = 0;
    for (char *c = p + 1; ; c++) {
        if (*c == '/' || *c == 0) {
            char vegso = *c;
            *c = 0;
            if (mkdir(p, 0755) != 0 && errno != EEXIST) rc = -1;
            *c = vegso;
            if (rc != 0 || vegso == 0) break;
        }
    }
    free(p);
    if (rc == 0 && !aur_fajl_konyvtar_e(ut)) {
        errno = ENOTDIR;
        rc = -1;
    }
    return semmi(rc, "nem hozható létre a könyvtár", ut->data);
}

/* fajl.torol(ut): fájl, hivatkozás vagy üres könyvtár törlése */
void *aur_fajl_torol(aur_str *ut) {
    int rc = unlink(ut->data);
    if (rc != 0 && (errno == EISDIR || errno == EPERM) && aur_fajl_konyvtar_e(ut)) rc = rmdir(ut->data);
    return semmi(rc, "nem törölhető", ut->data);
}

void *aur_fajl_atnevez(aur_str *regi, aur_str *uj) {
    return semmi(rename(regi->data, uj->data), "nem nevezhető át", regi->data);
}

void *aur_fajl_jogok(aur_str *ut, int64_t mod) {
    return semmi(chmod(ut->data, (mode_t)mod), "nem állíthatók be a jogok", ut->data);
}

/* fajl.hivatkozas(cel, ut): szimbolikus hivatkozás az ut helyen, amely a celra mutat */
void *aur_fajl_hivatkozas(aur_str *cel, aur_str *ut) {
    return semmi(symlink(cel->data, ut->data), "nem hozható létre a hivatkozás", ut->data);
}

/* ---- nyers (bájtsoros) be- és kimenet ---- */

/* egy fájlleíróból mindent beolvas; hibánál -1 (az errno-val) */
static int fd_olvas(int fd, aur_bajtok *b) {
    char darab[65536];
    for (;;) {
        ssize_t n = read(fd, darab, sizeof darab);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (n == 0) return 0;
        aur_bajtok_hozzaad(b, darab, n);
    }
}

static int fd_ir(int fd, const uint8_t *p, int64_t n) {
    while (n > 0) {
        ssize_t k = write(fd, p, (size_t)n);
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) return -1;
        p += k;
        n -= k;
    }
    return 0;
}

static int64_t nyers_olvas_body(aur_task *t) {
    aur_str *ut = t->data;
    void *eredmeny;
    int fd = open(ut->data, O_RDONLY | O_CLOEXEC);
    aur_bajtok *b = aur_bajtok_uj();
    if (fd < 0 || fd_olvas(fd, b) != 0) {
        char msg[600];
        snprintf(msg, sizeof msg, "nem olvasható a fájl: %.400s (%s)", ut->data, hibaok(errno));
        aur_release(b);
        eredmeny = result_err_cstr(&aur_result_obj_type, msg);
    } else {
        eredmeny = aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)b);
    }
    if (fd >= 0) close(fd);
    aur_release(ut);
    return (int64_t)(intptr_t)eredmeny;
}

/* fajl.olvas_nyers(ut): a fájl tartalma bájtsorként (Task[bajtok!]) */
void *aur_fajl_olvas_nyers(aur_str *ut) {
    aur_retain(ut); /* kölcsönkapott argumentum: a feladatnak saját hivatkozás kell */
    aur_task *t = aur_task_new(nyers_olvas_body, 0, K_OBJ);
    t->data = ut;
    aur_task_start(t);
    return t;
}

static int64_t nyers_ir_body(aur_task *t) {
    aur_str *ut = t->data;
    aur_bajtok *b = (aur_bajtok *)(intptr_t)t->args[0];
    void *eredmeny;
    int fd = open(ut->data, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0 || fd_ir(fd, b->data, b->len) != 0) {
        char msg[600];
        snprintf(msg, sizeof msg, "nem írható a fájl: %.400s (%s)", ut->data, hibaok(errno));
        eredmeny = result_err_cstr(&aur_result_int_type, msg);
    } else {
        eredmeny = aur_result_ok(&aur_result_int_type, 0);
    }
    if (fd >= 0) close(fd);
    aur_release(ut);
    aur_release(b);
    return (int64_t)(intptr_t)eredmeny;
}

/* fajl.ir_nyers(ut, b): a fájl felülírása a bájtsorral (Task[!]) */
void *aur_fajl_ir_nyers(aur_str *ut, aur_bajtok *b) {
    aur_retain(ut);
    aur_retain(b);
    aur_task *t = aur_task_new(nyers_ir_body, 1, K_OBJ);
    t->data = ut;
    t->args[0] = (int64_t)(intptr_t)b;
    aur_task_start(t);
    return t;
}

static int64_t stdin_nyers_body(aur_task *t) {
    (void)t;
    aur_bajtok *b = aur_bajtok_uj();
    aur_blokkol_kezd();
    fd_olvas(0, b);
    aur_blokkol_vege();
    return (int64_t)(intptr_t)b;
}

/* io.olvas_nyers(): a szabványos bemenet egésze bájtsorként (Task[bajtok]) */
void *aur_io_olvas_nyers(void) {
    aur_task *t = aur_task_new(stdin_nyers_body, 0, K_OBJ);
    aur_task_start(t);
    return t;
}

/* io.ir_nyers(b): a bájtok a szabványos kimenetre, változatlanul */
void aur_io_ir_nyers(aur_bajtok *b) {
    fflush(stdout);
    fd_ir(1, b->data, b->len);
}

/* ---- pszeudoterminál: egy program saját terminálon, a mester oldalt a hívó kezeli ---- */

#define PTY_MAX 256
static pid_t pty_gyerekek[PTY_MAX];

/* terminal.pty_indit(prog, args): új pszeudoterminál (a mérete a mostani terminálé), rajta a
 * program új munkamenetben, vezérlő terminálként; az eredmény a mester oldal leírója */
void *aur_terminal_pty_indit(aur_str *prog, aur_list *args) {
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    char nev[128];
    if (m < 0 || grantpt(m) != 0 || unlockpt(m) != 0 || ptsname_r(m, nev, sizeof nev) != 0) {
        if (m >= 0) close(m);
        return semmi_hiba("nem nyitható pszeudoterminál", NULL);
    }
    fcntl(m, F_SETFD, FD_CLOEXEC);
    struct winsize ws;
    if (ioctl(0, TIOCGWINSZ, &ws) == 0) ioctl(m, TIOCSWINSZ, &ws);
    char **argv = malloc(sizeof(char *) * (size_t)(args->len + 2));
    if (!argv) aur_fail(0, "elfogyott a memória");
    argv[0] = prog->data;
    for (int64_t i = 0; i < args->len; i++) argv[i + 1] = ((aur_str *)(intptr_t)args->data[i])->data;
    argv[args->len + 1] = NULL;
    pid_t p = fork();
    if (p == 0) {
        /* a gyerekben: csak aszinkron-jelzésbiztos hívások az exec-ig */
        setsid();
        int s = open(nev, O_RDWR);
        if (s < 0) _exit(127);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0);
        dup2(s, 1);
        dup2(s, 2);
        if (s > 2) close(s);
        int jelek[] = {SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGPIPE, SIGCHLD, SIGHUP, SIGTERM};
        for (size_t i = 0; i < sizeof jelek / sizeof jelek[0]; i++) signal(jelek[i], SIG_DFL);
        sigset_t ures;
        sigemptyset(&ures);
        sigprocmask(SIG_SETMASK, &ures, NULL);
        execvp(argv[0], argv);
        _exit(127);
    }
    free(argv);
    if (p < 0) {
        close(m);
        return semmi_hiba("a program nem indítható", prog->data);
    }
    if (m < PTY_MAX) pty_gyerekek[m] = p;
    return aur_result_ok(&aur_result_int_type, m);
}

/* a pszeudoterminálon futó program azonosítója (a rendszer.var_ra-hoz) */
int64_t aur_terminal_pty_pid(int64_t m) { return m >= 0 && m < PTY_MAX ? pty_gyerekek[m] : -1; }

/* legfeljebb max bájt a programtól (vár, amíg jön); üres: a program lezárta a terminált */
void *aur_terminal_pty_olvas(int64_t m, int64_t max) {
    if (max <= 0) max = 4096;
    uint8_t *p = xmalloc((size_t)max);
    aur_blokkol_kezd();
    ssize_t n;
    while ((n = read((int)m, p, (size_t)max)) < 0 && errno == EINTR) {
    }
    aur_blokkol_vege();
    if (n < 0 && errno != EIO) {
        free(p);
        return semmi_hiba("a pszeudoterminál nem olvasható", NULL);
    }
    aur_bajtok *b = aur_bajtok_uj();
    if (n > 0) aur_bajtok_hozzaad(b, p, n);
    free(p);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)b);
}

void *aur_terminal_pty_ir(int64_t m, aur_bajtok *b) {
    int64_t kesz = 0;
    while (kesz < b->len) {
        ssize_t k = write((int)m, b->data + kesz, (size_t)(b->len - kesz));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return semmi_hiba("a pszeudoterminálra nem írható", NULL);
        kesz += k;
    }
    return semmi_ok();
}

void aur_terminal_pty_meret(int64_t m, int64_t sorok, int64_t oszlopok) {
    struct winsize ws = {.ws_row = (unsigned short)sorok, .ws_col = (unsigned short)oszlopok};
    ioctl((int)m, TIOCSWINSZ, &ws);
}

/* ---- terminál (a héj sorszerkesztőjéhez és munkakezeléséhez) ---- */

static int term_vezerel;              /* a program átvette-e a terminált (munkakezelés) */
static pid_t term_eredeti_pgrp = -1;  /* kilépéskor ennek adja vissza az előteret */
static struct termios term_alap;      /* a terminál „főtt" (soronkénti) módja */
static int term_alap_van;

int64_t aur_terminal_e(void) { return isatty(0) && isatty(1); }

/* A terminál átvétele: a program saját folyamatcsoportja kerül előtérbe, és a munkakezelés
 * jelzéseit (Ctrl+C, Ctrl+Z, háttérből olvasás) figyelmen kívül hagyja – azok az előtérben futó
 * munkának szólnak. Vezérlő terminál nélkül (pl. az init /dev/console-ján) új munkamenetet nyit
 * a konzol valódi eszközén. */
void *aur_terminal_atvesz(void) {
    /* AURELA_TERMINAL: a megadott terminál legyen a vezérlő terminál (pl. az init a képernyőn,
     * a /dev/tty1-en is indít egy héjat); a gyerekfolyamatok már nem öröklik */
    const char *kert = getenv("AURELA_TERMINAL");
    int kert_van = kert && *kert;
    if (!kert_van && !isatty(0)) {
        errno = ENOTTY;
        return semmi_hiba("a terminál nem vehető át", NULL);
    }
    if (kert_van || tcgetpgrp(0) < 0) {
        char eszkoz[80] = "/dev/tty1", sor[256] = {0};
        FILE *f = kert_van ? NULL : fopen("/sys/class/tty/console/active", "r");
        if (kert_van) {
            snprintf(eszkoz, sizeof eszkoz, "%s", kert);
            unsetenv("AURELA_TERMINAL");
        }
        if (f) {
            if (fgets(sor, sizeof sor, f)) {
                char *utolso = NULL, *tok = strtok(sor, " \n");
                for (; tok; tok = strtok(NULL, " \n")) utolso = tok;
                if (utolso && strcmp(utolso, "tty0") != 0) snprintf(eszkoz, sizeof eszkoz, "/dev/%.60s", utolso);
            }
            fclose(f);
        }
        setsid();
        int fd = open(eszkoz, O_RDWR);
        if (fd < 0 || ioctl(fd, TIOCSCTTY, 1) != 0) {
            if (fd >= 0) close(fd);
            return semmi_hiba("nem lett vezérlő terminál", eszkoz);
        }
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2) close(fd);
    } else {
        /* mint a bash: megvárjuk, amíg előtérbe kerülünk */
        while (tcgetpgrp(0) != getpgrp()) kill(-getpgrp(), SIGTTIN);
        term_eredeti_pgrp = getpgrp();
    }
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGTTIN, SIG_IGN);
    signal(SIGTTOU, SIG_IGN);
    if (getpgrp() != getpid()) setpgid(0, 0);
    tcsetpgrp(0, getpgrp());
    if (tcgetattr(0, &term_alap) == 0) term_alap_van = 1;
    term_vezerel = 1;
    return semmi_ok();
}

/* A terminál visszaadása kilépés előtt: az eredeti mód és az eredeti előtér. */
void aur_terminal_visszaad(void) {
    if (!term_vezerel) return;
    if (term_alap_van) tcsetattr(0, TCSADRAIN, &term_alap);
    if (term_eredeti_pgrp > 0) tcsetpgrp(0, term_eredeti_pgrp);
}

/* terminal.nyers(be): nyers mód (minden billentyű azonnal, visszhang és jelzések nélkül) vagy vissza */
void *aur_terminal_nyers(int64_t be) {
    struct termios t;
    if (tcgetattr(0, &t) != 0) return semmi_hiba("a terminál módja nem kérdezhető le", NULL);
    if (!term_alap_van) {
        term_alap = t;
        term_alap_van = 1;
    }
    t = term_alap;
    if (be) {
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
    }
    return semmi(tcsetattr(0, TCSADRAIN, &t), "a terminál módja nem állítható", NULL);
}

/* egy bájt a bemenetről; ms >= 0: legfeljebb ennyit vár. 1: sikerült, 0: nincs (vagy fájl vége) */
static int bajt_olvas(unsigned char *c, int ms) {
    if (ms >= 0) {
        struct pollfd p = {0, POLLIN, 0};
        int r;
        do r = poll(&p, 1, ms);
        while (r < 0 && errno == EINTR);
        if (r <= 0) return 0;
    }
    ssize_t n;
    do n = read(0, c, 1);
    while (n < 0 && errno == EINTR);
    return n == 1;
}

/* Egy billentyű: egy UTF-8 karakter, vezérlőkarakter, vagy egy teljes escape-szekvencia
 * (pl. "\x1b[A" a felfelé nyíl). Fájl végén üres szöveg. */
static int64_t billentyu_body(aur_task *t) {
    (void)t;
    unsigned char b[16];
    int n = 0;
    aur_blokkol_kezd();
    int van = bajt_olvas(&b[0], -1);
    aur_blokkol_vege();
    if (van) {
        n = 1;
        if (b[0] == 0x1b) {
            if (bajt_olvas(&b[1], 40)) {
                n = 2;
                if (b[1] == '[' || b[1] == 'O') {
                    while (n < 15 && bajt_olvas(&b[n], 40)) {
                        unsigned char c = b[n++];
                        if (b[1] == 'O' || (c >= 0x40 && c <= 0x7e)) break;
                    }
                }
            }
        } else if (b[0] >= 0xC0) {
            int kell = b[0] >= 0xF0 ? 3 : b[0] >= 0xE0 ? 2 : 1;
            for (int i = 0; i < kell && bajt_olvas(&b[n], 100); i++) n++;
        }
    }
    return (int64_t)(intptr_t)str_new((const char *)b, n);
}

void *aur_terminal_billentyu(void) {
    aur_task *t = aur_task_new(billentyu_body, 0, K_OBJ);
    aur_task_start(t);
    return t;
}

int64_t aur_terminal_oszlopok(void) {
    struct winsize w;
    if (ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_col > 0) return w.ws_col;
    return 80;
}

int64_t aur_terminal_sorok(void) {
    struct winsize w;
    if (ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_row > 0) return w.ws_row;
    return 24;
}

/* terminal.tty_bemenet(): a szabványos bemenet a vezérlő terminál lesz (a csőből olvasó lapozó
 * így a billentyűket a terminálról kapja) */
void *aur_terminal_tty_bemenet(void) {
    int fd = open("/dev/tty", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return semmi_hiba("a terminál nem nyitható meg", "/dev/tty");
    int rc = dup2(fd, 0);
    close(fd);
    return semmi(rc < 0 ? -1 : 0, "a terminál nem nyitható meg", "/dev/tty");
}

/* ---- csővezetékek és munkák ---- */

/* Egy munka: egy csővezeték folyamatai, közös folyamatcsoportban (a csoport = az első folyamat).
 * Munkakezelés nélkül (a program nem vette át a terminált, pl. parancsfájl) az előtérmunka a
 * program csoportjában marad, mint a bash-nél: így előtérben van, olvashat a
 * terminálról; a pgid ekkor csak a munka azonosítója (az első folyamat). */
typedef struct munka {
    pid_t pgid;
    int sajat_csoport;
    int n;
    pid_t *pidek;
    int *kesz;
    int utolso_kod;
    int megallt;
    struct termios mod; /* megálláskor a munka terminálmódja (folytatáskor visszaáll) */
    int mod_van;
    struct munka *kov;
} munka;

static munka *munkak;

static munka *munka_keres(pid_t pgid) {
    for (munka *m = munkak; m; m = m->kov)
        if (m->pgid == pgid) return m;
    return NULL;
}

static void munka_torol(munka *m) {
    for (munka **pp = &munkak; *pp; pp = &(*pp)->kov)
        if (*pp == m) {
            *pp = m->kov;
            break;
        }
    free(m->pidek);
    free(m->kesz);
    free(m);
}

static int munka_kesz(munka *m) {
    for (int i = 0; i < m->n; i++)
        if (!m->kesz[i]) return 0;
    return 1;
}

/* jelzés a munka minden (még futó) folyamatának */
static void munka_jelzes(munka *m, int jel) {
    if (m->sajat_csoport) {
        kill(-m->pgid, jel);
        return;
    }
    for (int i = 0; i < m->n; i++)
        if (!m->kesz[i]) kill(m->pidek[i], jel);
}

/* waitpid a munka folyamataira (saját csoport nélkül egyenként, hogy más gyereket ne gyűjtsön be) */
static pid_t munka_var(munka *m, int *st, int opciok) {
    if (m->sajat_csoport) return waitpid(-m->pgid, st, opciok);
    for (int i = 0; i < m->n; i++) {
        if (m->kesz[i]) continue;
        pid_t p = waitpid(m->pidek[i], st, opciok);
        if (p != 0 || !(opciok & WNOHANG)) return p;
    }
    if (munka_kesz(m)) {
        errno = ECHILD;
        return -1;
    }
    return 0;
}

/* egy waitpid-eredmény bejegyzése a munkába */
static void munka_jelent(munka *m, pid_t p, int st) {
    for (int i = 0; i < m->n; i++) {
        if (m->pidek[i] != p) continue;
        if (WIFSTOPPED(st)) {
            m->megallt = 1;
        } else if (WIFCONTINUED(st)) {
            m->megallt = 0;
        } else {
            m->kesz[i] = 1;
            if (i == m->n - 1) m->utolso_kod = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        }
        return;
    }
}

/* [állapot, kód, csoport]: állapot 0 = fut (háttérben), 1 = befejeződött, 2 = megállt */
static aur_list *munka_eredmeny(munka *m) {
    aur_list *out = aur_list_new(&aur_list_int_type, 3);
    int kesz = munka_kesz(m);
    aur_list_push(out, kesz ? 1 : m->megallt ? 2 : 0);
    aur_list_push(out, kesz ? m->utolso_kod : 0);
    aur_list_push(out, m->pgid);
    if (kesz) munka_torol(m);
    return out;
}

/* A munka előtérben: megkapja a terminált, és megvárjuk, amíg befejeződik vagy megáll. */
static aur_list *munka_eloterben(munka *m) {
    if (term_vezerel && m->sajat_csoport) {
        tcsetpgrp(0, m->pgid);
        if (m->megallt && m->mod_van) tcsetattr(0, TCSADRAIN, &m->mod);
    }
    /* a megállt munka folytatása; frissen indultnál is: ha a terminál átadása előtt olvasott, megállt */
    munka_jelzes(m, SIGCONT);
    m->megallt = 0;
    aur_blokkol_kezd();
    while (!munka_kesz(m) && !m->megallt) {
        int st;
        pid_t p = munka_var(m, &st, WUNTRACED);
        if (p < 0) {
            if (errno == EINTR) continue;
            for (int i = 0; i < m->n; i++) m->kesz[i] = 1; /* már nincs kire várni */
            break;
        }
        munka_jelent(m, p, st);
    }
    aur_blokkol_vege();
    if (term_vezerel && m->sajat_csoport) {
        if (m->megallt) m->mod_van = tcgetattr(0, &m->mod) == 0;
        tcsetpgrp(0, getpgrp());
        if (term_alap_van) tcsetattr(0, TCSADRAIN, &term_alap);
    }
    return munka_eredmeny(m);
}

static void *munka_hiba(const char *msg) { return result_err_cstr(&aur_result_obj_type, msg); }

/* a parancs útja, ahogy a posix_spawnp is keresi: "/"-t tartalmazó név maga, különben a PATH-ban */
static int futtathato_keres(const char *nev, char *ki, size_t meret) {
    if (strchr(nev, '/')) {
        snprintf(ki, meret, "%s", nev);
        return 1;
    }
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/bin:/usr/bin";
    while (*path) {
        const char *v = strchr(path, ':');
        size_t h = v ? (size_t)(v - path) : strlen(path);
        snprintf(ki, meret, "%.*s%s%s", (int)h, path, h ? "/" : "", nev);
        if (access(ki, X_OK) == 0) return 1;
        if (!v) break;
        path = v + 1;
    }
    return 0;
}

/* rendszer.csovezetek(parancsok, atiranyitasok, eloter): a parancsok csővel összekötve, közös
 * folyamatcsoportban. Az i. parancs átirányításai hármasok: [fd, mód, cél], a mód "r" (olvasás),
 * "w" (felülírás), "a" (hozzáfűzés) vagy "d" (a cél fd másolata, pl. 2>&1). Előtérben megvárja;
 * az eredmény [állapot, kód, csoport] ([int]!). */
void *aur_rendszer_csovezetek(aur_list *parancsok, aur_list *atir, int64_t eloter) {
    int n = (int)parancsok->len;
    if (n == 0) return munka_hiba("üres csővezeték");
    fflush(stdout); /* a program eddigi kiírása a gyermekfolyamatoké előtt jelenjen meg */
    munka *m = calloc(1, sizeof(munka));
    if (!m) aur_fail(0, "elfogyott a memória");
    m->pidek = calloc((size_t)n, sizeof(pid_t));
    m->kesz = calloc((size_t)n, sizeof(int));
    if (!m->pidek || !m->kesz) aur_fail(0, "elfogyott a memória");
    /* háttérmunka mindig saját csoportot kap (a csoportjelzés így mindegyikét eléri, pl. az
     * xinit szerverének); előtérben csak munkakezeléssel, különben olvashat a terminálról */
    m->sajat_csoport = term_vezerel || !eloter;
    int elozo = -1;
    for (int i = 0; i < n; i++) {
        aur_list *argl = (aur_list *)(intptr_t)parancsok->data[i];
        if (argl->len == 0) {
            if (elozo >= 0) close(elozo);
            if (i > 0) munka_jelzes(m, SIGTERM);
            free(m->pidek), free(m->kesz), free(m);
            return munka_hiba("üres parancs a csővezetékben");
        }
        char **argv = malloc(sizeof(char *) * (size_t)(argl->len + 1));
        if (!argv) aur_fail(0, "elfogyott a memória");
        for (int64_t k = 0; k < argl->len; k++) argv[k] = ((aur_str *)(intptr_t)argl->data[k])->data;
        argv[argl->len] = NULL;
        int cso[2] = {-1, -1};
        if (i < n - 1 && pipe2(cso, O_CLOEXEC) != 0) aur_fail(0, "nem hozható létre cső");

        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        if (elozo >= 0) posix_spawn_file_actions_adddup2(&fa, elozo, 0);
        if (cso[1] >= 0) posix_spawn_file_actions_adddup2(&fa, cso[1], 1);
        if (i < atir->len) {
            aur_list *r = (aur_list *)(intptr_t)atir->data[i];
            for (int64_t k = 0; k + 2 < r->len; k += 3) {
                int fd = atoi(((aur_str *)(intptr_t)r->data[k])->data);
                const char *mod = ((aur_str *)(intptr_t)r->data[k + 1])->data;
                const char *cel = ((aur_str *)(intptr_t)r->data[k + 2])->data;
                if (mod[0] == 'r') posix_spawn_file_actions_addopen(&fa, fd, cel, O_RDONLY, 0);
                else if (mod[0] == 'w') posix_spawn_file_actions_addopen(&fa, fd, cel, O_WRONLY | O_CREAT | O_TRUNC, 0666);
                else if (mod[0] == 'a') posix_spawn_file_actions_addopen(&fa, fd, cel, O_WRONLY | O_CREAT | O_APPEND, 0666);
                else if (mod[0] == 'd') posix_spawn_file_actions_adddup2(&fa, atoi(cel), fd);
            }
        }
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        sigset_t alap, ures;
        sigemptyset(&alap);
        sigemptyset(&ures);
        int jelek[] = {SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGPIPE, SIGCHLD};
        for (size_t k = 0; k < sizeof jelek / sizeof jelek[0]; k++) sigaddset(&alap, jelek[k]);
        posix_spawnattr_setsigdefault(&at, &alap);
        posix_spawnattr_setsigmask(&at, &ures);
        short jelzok = POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
        if (m->sajat_csoport) {
            posix_spawnattr_setpgroup(&at, i == 0 ? 0 : m->pgid);
            jelzok |= POSIX_SPAWN_SETPGROUP;
        }
        posix_spawnattr_setflags(&at, jelzok);
        pid_t pid;
        int rc = posix_spawnp(&pid, argv[0], &fa, &at, argv, environ);
        if (rc == ENOEXEC) {
            /* #! nélküli parancsfájl: mint az execvp, a /bin/sh futtatja */
            char ut[4096];
            if (futtathato_keres(argv[0], ut, sizeof ut)) {
                char **shv = malloc(sizeof(char *) * (size_t)(argl->len + 2));
                if (!shv) aur_fail(0, "elfogyott a memória");
                shv[0] = "/bin/sh";
                shv[1] = ut;
                for (int64_t k = 1; k <= argl->len; k++) shv[k + 1] = argv[k];
                rc = posix_spawn(&pid, "/bin/sh", &fa, &at, shv, environ);
                free(shv);
            }
        }
        posix_spawnattr_destroy(&at);
        posix_spawn_file_actions_destroy(&fa);
        if (cso[1] >= 0) close(cso[1]);
        if (elozo >= 0) close(elozo);
        elozo = cso[0];
        if (rc != 0) {
            char msg[600];
            snprintf(msg, sizeof msg, "nem indítható: %.400s (%s)", argv[0], hibaok(rc));
            free(argv);
            if (elozo >= 0) close(elozo);
            if (i > 0) {
                /* a már elindult tagok leállítása és begyűjtése */
                munka_jelzes(m, SIGTERM);
                munka_jelzes(m, SIGCONT);
                for (int k = 0; k < i; k++) waitpid(m->pidek[k], NULL, 0);
            }
            free(m->pidek), free(m->kesz), free(m);
            return munka_hiba(msg);
        }
        free(argv);
        if (i == 0) m->pgid = pid;
        if (m->sajat_csoport) setpgid(pid, m->pgid); /* a szülőben is: így nincs versenyhelyzet a csoport létrejöttével */
        m->pidek[i] = pid;
        m->n = i + 1;
    }
    m->kov = munkak;
    munkak = m;
    aur_list *eredmeny = eloter ? munka_eloterben(m) : munka_eredmeny(m);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)eredmeny);
}

/* rendszer.munka_folytat(csoport, eloter): megállt vagy háttérben futó munka folytatása;
 * előtérben megvárja ([int]!, mint a csovezetek) */
void *aur_rendszer_munka_folytat(int64_t pgid, int64_t eloter) {
    munka *m = munka_keres((pid_t)pgid);
    if (!m) return munka_hiba("nincs ilyen munka");
    fflush(stdout);
    if (eloter) return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)munka_eloterben(m));
    munka_jelzes(m, SIGCONT);
    m->megallt = 0;
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)munka_eredmeny(m));
}

/* rendszer.munka_allapot(csoport): várakozás nélkül; [állapot, kód, csoport], ismeretlen
 * csoportnál az állapot -1. A befejeződött munka ezzel kikerül a nyilvántartásból. */
void *aur_rendszer_munka_allapot(int64_t pgid) {
    munka *m = munka_keres((pid_t)pgid);
    if (!m) {
        aur_list *out = aur_list_new(&aur_list_int_type, 3);
        aur_list_push(out, -1);
        aur_list_push(out, 0);
        aur_list_push(out, pgid);
        return out;
    }
    for (;;) {
        int st;
        pid_t p = munka_var(m, &st, WNOHANG | WUNTRACED | WCONTINUED);
        if (p == 0) break;
        if (p < 0) {
            if (errno == EINTR) continue;
            for (int i = 0; i < m->n; i++) m->kesz[i] = 1;
            break;
        }
        munka_jelent(m, p, st);
    }
    return munka_eredmeny(m);
}

int64_t aur_rendszer_szulo(void) { return (int64_t)getppid(); }

/* rendszer.jelzes_kuld(pid, jel): jelzés egy folyamatnak (a pid pozitív) */
void *aur_rendszer_jelzes_kuld(int64_t pid, int64_t jel) {
    if (pid <= 0) {
        errno = EINVAL;
        return semmi_hiba("a jelzés címzettje pozitív folyamatazonosító (mindenkinek: jelzes_mindenkinek)", NULL);
    }
    char mit[64];
    snprintf(mit, sizeof mit, "nem küldhető jelzés a(z) %lld folyamatnak", (long long)pid);
    return semmi(kill((pid_t)pid, (int)jel), mit, NULL);
}

/* rendszer.jelzes_csoportnak(csoport, jel): egy folyamatcsoport (pl. a héj egy munkája) minden tagjának */
void *aur_rendszer_jelzes_csoportnak(int64_t csoport, int64_t jel) {
    if (csoport <= 1) {
        errno = EINVAL;
        return semmi_hiba("a folyamatcsoport azonosítója 1-nél nagyobb", NULL);
    }
    char mit[64];
    snprintf(mit, sizeof mit, "nem küldhető jelzés a(z) %lld csoportnak", (long long)csoport);
    return semmi(kill(-(pid_t)csoport, (int)jel), mit, NULL);
}

/* rendszer.jelzes_mindenkinek(jel): minden folyamatnak, amelynek a program küldhet (önmagán és az
 * initen kívül) – az init így állítja le a rendszert */
void *aur_rendszer_jelzes_mindenkinek(int64_t jel) {
    int rc = kill(-1, (int)jel);
    if (rc != 0 && errno == ESRCH) rc = 0; /* nincs más folyamat: nem hiba */
    return semmi(rc, "nem küldhető jelzés", NULL);
}

void *aur_rendszer_jelzes_figyelmen_kivul(int64_t jel) {
    return semmi(signal((int)jel, SIG_IGN) == SIG_ERR ? -1 : 0, "a jelzés nem hagyható figyelmen kívül", NULL);
}

void *aur_rendszer_jelzes_alap(int64_t jel) {
    return semmi(signal((int)jel, SIG_DFL) == SIG_ERR ? -1 : 0, "a jelzés kezelése nem állítható vissza", NULL);
}

void *aur_rendszer_jelzes_neve(int64_t jel) {
    static const char *nevek[] = {[1] = "SIGHUP", [2] = "SIGINT", [3] = "SIGQUIT", [4] = "SIGILL", [5] = "SIGTRAP",
        [6] = "SIGABRT", [7] = "SIGBUS", [8] = "SIGFPE", [9] = "SIGKILL", [10] = "SIGUSR1", [11] = "SIGSEGV",
        [12] = "SIGUSR2", [13] = "SIGPIPE", [14] = "SIGALRM", [15] = "SIGTERM", [17] = "SIGCHLD", [18] = "SIGCONT",
        [19] = "SIGSTOP", [20] = "SIGTSTP", [21] = "SIGTTIN", [22] = "SIGTTOU", [28] = "SIGWINCH", [30] = "SIGPWR"};
    char tmp[32];
    if (jel > 0 && jel < (int64_t)(sizeof nevek / sizeof nevek[0]) && nevek[jel]) return cstr(nevek[jel]);
    snprintf(tmp, sizeof tmp, "jelzés %lld", (long long)jel);
    return cstr(tmp);
}

/* rendszer.ctrl_alt_del_jelzes(): a Ctrl+Alt+Del ne indítsa újra azonnal a gépet, hanem SIGINT-et
 * küldjön az initnek (csak PID 1-ként vagy CAP_SYS_BOOT joggal) */
void *aur_rendszer_ctrl_alt_del_jelzes(void) {
    return semmi(reboot(RB_DISABLE_CAD), "a Ctrl+Alt+Del kezelése nem állítható át", NULL);
}

/* rendszer.kornyezet_nevek(): a környezeti változók nevei ábécérendben */
void *aur_rendszer_kornyezet_nevek(void) {
    size_t db = 0;
    while (environ[db]) db++;
    char **nevek = malloc(sizeof(char *) * (db + 1));
    if (!nevek) aur_fail(0, "elfogyott a memória");
    size_t k = 0;
    for (size_t i = 0; i < db; i++) {
        const char *eq = strchr(environ[i], '=');
        if (eq) nevek[k++] = strndup(environ[i], (size_t)(eq - environ[i]));
    }
    qsort(nevek, k, sizeof(char *), nev_hasonlit);
    aur_list *out = aur_list_new(&aur_list_obj_type, (int64_t)k);
    for (size_t i = 0; i < k; i++) {
        aur_list_push(out, (int64_t)(intptr_t)cstr(nevek[i]));
        free(nevek[i]);
    }
    free(nevek);
    return out;
}

void *aur_rendszer_kornyezet_torol(aur_str *nev) {
    return semmi(unsetenv(nev->data), "nem törölhető a környezeti változó", nev->data);
}

/* fajl.info(ut): lstat – [típus, jogok, méret, módosítás (unix mp), uid, gid, linkszám, inode, blokkok];
 * a típus 0 = fájl, 1 = könyvtár, 2 = szimbolikus hivatkozás, 3 = egyéb (eszköz, cső, socket) */
void *aur_fajl_info(aur_str *ut) {
    struct stat st;
    if (lstat(ut->data, &st) != 0) {
        char msg[600];
        snprintf(msg, sizeof msg, "%.400s: %s", ut->data, hibaok(errno));
        return result_err_cstr(&aur_result_obj_type, msg);
    }
    int64_t tipus = S_ISREG(st.st_mode) ? 0 : S_ISDIR(st.st_mode) ? 1 : S_ISLNK(st.st_mode) ? 2 : 3;
    int64_t v[9] = {tipus, (int64_t)(st.st_mode & 07777), (int64_t)st.st_size, (int64_t)st.st_mtime,
                    (int64_t)st.st_uid, (int64_t)st.st_gid, (int64_t)st.st_nlink, (int64_t)st.st_ino,
                    (int64_t)st.st_blocks};
    aur_list *l = aur_list_new(&aur_list_int_type, 9);
    for (int i = 0; i < 9; i++) aur_list_push(l, v[i]);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)l);
}

void *aur_fajl_hivatkozas_celja(aur_str *ut) {
    char cel[4096];
    ssize_t n = readlink(ut->data, cel, sizeof cel - 1);
    if (n < 0) {
        char msg[600];
        snprintf(msg, sizeof msg, "%.400s: %s", ut->data, hibaok(errno));
        return result_err_cstr(&aur_result_obj_type, msg);
    }
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)str_new(cel, n));
}

/* fajl.idobelyeg(ut, mp): a hozzáférés és a módosítás ideje; mp < 0: most */
void *aur_fajl_idobelyeg(aur_str *ut, int64_t mp) {
    struct timespec t[2];
    if (mp < 0) {
        t[0].tv_nsec = t[1].tv_nsec = UTIME_NOW;
        t[0].tv_sec = t[1].tv_sec = 0;
    } else {
        t[0].tv_sec = t[1].tv_sec = (time_t)mp;
        t[0].tv_nsec = t[1].tv_nsec = 0;
    }
    return semmi(utimensat(AT_FDCWD, ut->data, t, 0), "nem állítható az időbélyeg", ut->data);
}

/* fajl.tulajdonos(ut, uid, gid): -1 a változatlan */
void *aur_fajl_tulajdonos(aur_str *ut, int64_t uid, int64_t gid) {
    return semmi(lchown(ut->data, (uid_t)uid, (gid_t)gid), "nem állítható a tulajdonos", ut->data);
}

/* rendszer.fajlrendszer(ut): statvfs – [blokkméret, összes, szabad, elérhető (blokkban)] */
void *aur_rendszer_fajlrendszer(aur_str *ut) {
    struct statvfs s;
    if (statvfs(ut->data, &s) != 0) {
        char msg[600];
        snprintf(msg, sizeof msg, "%.400s: %s", ut->data, hibaok(errno));
        return result_err_cstr(&aur_result_obj_type, msg);
    }
    int64_t v[4] = {(int64_t)s.f_frsize, (int64_t)s.f_blocks, (int64_t)s.f_bfree, (int64_t)s.f_bavail};
    aur_list *l = aur_list_new(&aur_list_int_type, 4);
    for (int i = 0; i < 4; i++) aur_list_push(l, v[i]);
    return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)l);
}

int64_t aur_rendszer_ido_unix(void) { return (int64_t)time(NULL); }

/* ido.mikro(): monoton óra mikroszekundumban (időmérésre; a kezdőpontja tetszőleges) */
int64_t aur_rendszer_ido_mikro(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* rendszer.gyerek_cpu(): a begyűjtött gyerekfolyamatok CPU-ideje: [felhasználói, rendszer] µs */
void *aur_rendszer_gyerek_cpu(void) {
    struct rusage r;
    memset(&r, 0, sizeof r);
    getrusage(RUSAGE_CHILDREN, &r);
    aur_list *out = aur_list_new(&aur_list_int_type, 2);
    aur_list_push(out, (int64_t)r.ru_utime.tv_sec * 1000000 + r.ru_utime.tv_usec);
    aur_list_push(out, (int64_t)r.ru_stime.tv_sec * 1000000 + r.ru_stime.tv_usec);
    return out;
}

void *aur_io_program_neve(void) { return cstr(prog_argc > 0 ? prog_argv[0] : ""); }

/* fajl.futtathato(ut): futtatható közönséges fájl-e (a héj parancskereséséhez) */
int64_t aur_fajl_futtathato(aur_str *ut) {
    struct stat st;
    return stat(ut->data, &st) == 0 && S_ISREG(st.st_mode) && access(ut->data, X_OK) == 0;
}

/* ---- parancssor és kilépés ---- */


/* io.kiir(szoveg): kiírás sortörés nélkül, azonnal (a print-tel azonos zár alatt) */
void aur_io_kiir(aur_str *s) {
    flockfile(stdout);
    fwrite(s->data, 1, (size_t)s->len, stdout);
    fflush_unlocked(stdout);
    funlockfile(stdout);
}

/* io.hibat_ir(szoveg): egy sor a szabványos hibakimenetre (előtte a kimenet ürül, hogy a sorrend megmaradjon) */
void aur_io_hibat_ir(aur_str *s) {
    fflush(stdout);
    flockfile(stderr);
    fwrite(s->data, 1, (size_t)s->len, stderr);
    putc_unlocked('\n', stderr);
    funlockfile(stderr);
}

/* io.argumentumok(): a parancssori argumentumok (a program neve nélkül) */
void *aur_io_argumentumok(void) {
    aur_list *out = aur_list_new(&aur_list_obj_type, prog_argc > 1 ? prog_argc - 1 : 0);
    for (int i = 1; i < prog_argc; i++)
        aur_list_push(out, (int64_t)(intptr_t)str_new(prog_argv[i], (int64_t)strlen(prog_argv[i])));
    return out;
}

/* io.kilep(kod): a program azonnali befejezése a megadott kilépési kóddal */
void aur_io_kilep(int64_t code) {
    fflush(stdout);
    exit((int)code);
}

