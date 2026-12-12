/*
 * Az Aurela futtatókörnyezete – halo réteg: TCP- és UDP-socketek, hálózati felületek beállítása,
 * névfeloldás (/etc/hosts és DNS a /etc/resolv.conf névszervereivel, saját lekérdezéssel – a
 * statikus, musl-os binárisban is működik).
 *
 * A socketek egész számú leírók. A blokkoló hívások (connect, accept, recv, send) az
 * aur_blokkol_kezd / aur_blokkol_vege között állnak, így egy hálózatra váró feladat nem tartja
 * fel a többit. Minden cím IPv4 (pontozott alak vagy név).
 */
#include "aurela_rt.h"
#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

static const char *ok_szoveg(int e) {
    switch (e) {
    case ECONNREFUSED: return "a kapcsolatot elutasították";
    case ETIMEDOUT: return "időtúllépés";
    case EAGAIN: return "időtúllépés (nem jött adat)";
    case EHOSTUNREACH: return "a gép nem érhető el";
    case ENETUNREACH: return "a hálózat nem érhető el";
    case ECONNRESET: return "a kapcsolatot a másik fél bontotta";
    case EADDRINUSE: return "a cím már foglalt";
    case EADDRNOTAVAIL: return "a cím nem rendelhető hozzá";
    case EPIPE: return "a kapcsolat lezárult";
    case ENODEV: return "nincs ilyen hálózati felület";
    case EPERM: return "a művelet nem engedélyezett (root jog kell)";
    case EACCES: return "hozzáférés megtagadva";
    case EEXIST: return "már létezik";
    case EINVAL: return "érvénytelen argumentum";
    default: return strerror(e);
    }
}

static void *hiba(const char *mit, const char *mire) {
    char uz[600];
    int e = errno;
    if (mire && *mire) snprintf(uz, sizeof uz, "%s: %.300s (%s)", mit, mire, ok_szoveg(e));
    else snprintf(uz, sizeof uz, "%s (%s)", mit, ok_szoveg(e));
    return result_err_cstr(&aur_result_int_type, uz);
}

static void *hiba_uz(const char *uz) { return result_err_cstr(&aur_result_int_type, uz); }
static void *semmi_ok(void) { return aur_result_ok(&aur_result_int_type, 0); }
static void *int_ok(int64_t v) { return aur_result_ok(&aur_result_int_type, v); }
static void *obj_ok(void *o) { return aur_result_ok(&aur_result_obj_type, (int64_t)(intptr_t)o); }
static aur_str *cstr_uj(const char *s) { return str_new(s, (int64_t)strlen(s)); }

/* ---- névfeloldás ---- */

/* /etc/hosts: az első egyező sor IPv4-címe */
static int hosts_keres(const char *nev, struct in_addr *ki) {
    FILE *f = fopen("/etc/hosts", "r");
    if (!f) return 0;
    char sor[512];
    int talalt = 0;
    while (!talalt && fgets(sor, sizeof sor, f)) {
        char *hash = strchr(sor, '#');
        if (hash) *hash = 0;
        char *ment = NULL;
        char *cim = strtok_r(sor, " \t\r\n", &ment);
        if (!cim) continue;
        struct in_addr a;
        if (inet_pton(AF_INET, cim, &a) != 1) continue;
        for (char *n; (n = strtok_r(NULL, " \t\r\n", &ment));) {
            if (strcasecmp(n, nev) == 0) {
                *ki = a;
                talalt = 1;
                break;
            }
        }
    }
    fclose(f);
    return talalt;
}

/* egy DNS-lekérdezés (A rekord) egy névszerverhez; 1: siker */
static int dns_kerdez(struct in_addr szerver, const char *nev, struct in_addr *ki) {
    uint8_t q[512];
    int n = 0;
    uint16_t id = (uint16_t)(getpid() ^ time(NULL));
    q[n++] = id >> 8;
    q[n++] = id & 0xff;
    q[n++] = 0x01; /* rekurzió kérése */
    q[n++] = 0x00;
    q[n++] = 0; q[n++] = 1; /* 1 kérdés */
    memset(q + n, 0, 6);
    n += 6;
    for (const char *p = nev; *p;) {
        const char *pont = strchr(p, '.');
        size_t h = pont ? (size_t)(pont - p) : strlen(p);
        if (h == 0 || h > 63 || n + (int)h + 6 > (int)sizeof q) return 0;
        q[n++] = (uint8_t)h;
        memcpy(q + n, p, h);
        n += (int)h;
        p += h;
        if (*p == '.') p++;
    }
    q[n++] = 0;
    q[n++] = 0; q[n++] = 1; /* A */
    q[n++] = 0; q[n++] = 1; /* IN */

    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return 0;
    struct timeval tv = {2, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    sa.sin_addr = szerver;
    int siker = 0;
    for (int probalkozas = 0; probalkozas < 2 && !siker; probalkozas++) {
        if (sendto(s, q, (size_t)n, 0, (struct sockaddr *)&sa, sizeof sa) != n) break;
        uint8_t v[1500];
        aur_blokkol_kezd();
        ssize_t m = recv(s, v, sizeof v, 0);
        aur_blokkol_vege();
        if (m < 12 || v[0] != q[0] || v[1] != q[1]) continue;
        int valaszok = (v[6] << 8) | v[7];
        int i = 12;
        /* a kérdés átlépése */
        while (i < m && v[i]) i += (v[i] & 0xc0) ? 1 : v[i] + 1;
        i += 5;
        for (int k = 0; k < valaszok && i < m; k++) {
            /* név: tömörített mutató vagy címkék */
            while (i < m && v[i] && !(v[i] & 0xc0)) i += v[i] + 1;
            i += (i < m && (v[i] & 0xc0)) ? 2 : 1;
            if (i + 10 > m) break;
            int tipus = (v[i] << 8) | v[i + 1];
            int hossz = (v[i + 8] << 8) | v[i + 9];
            i += 10;
            if (tipus == 1 && hossz == 4 && i + 4 <= m) {
                memcpy(ki, v + i, 4);
                siker = 1;
                break;
            }
            i += hossz;
        }
        if (!siker) break; /* válasz jött, de A rekord nélkül */
    }
    close(s);
    return siker;
}

static int felold(const char *nev, struct in_addr *ki) {
    if (inet_pton(AF_INET, nev, ki) == 1) return 1;
    if (strcmp(nev, "localhost") == 0) {
        ki->s_addr = htonl(INADDR_LOOPBACK);
        return 1;
    }
    if (hosts_keres(nev, ki)) return 1;
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return 0;
    char sor[256];
    int siker = 0;
    while (!siker && fgets(sor, sizeof sor, f)) {
        char cim[64];
        struct in_addr sz;
        if (sscanf(sor, "nameserver %63s", cim) == 1 && inet_pton(AF_INET, cim, &sz) == 1)
            siker = dns_kerdez(sz, nev, ki);
    }
    fclose(f);
    return siker;
}

/* halo.feloldas(nev): IPv4-cím pontozott alakban */
void *aur_halo_feloldas(aur_str *nev) {
    struct in_addr a;
    if (!felold(nev->data, &a)) {
        char uz[400];
        snprintf(uz, sizeof uz, "a név nem oldható fel: %.300s", nev->data);
        return hiba_uz(uz);
    }
    char ki[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a, ki, sizeof ki);
    return obj_ok(cstr_uj(ki));
}

static int cim_keszit(aur_str *cim, int64_t port, struct sockaddr_in *sa) {
    memset(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    sa->sin_port = htons((uint16_t)port);
    if (cim->len == 0) {
        sa->sin_addr.s_addr = htonl(INADDR_ANY);
        return 1;
    }
    return felold(cim->data, &sa->sin_addr);
}

/* ---- socketek ---- */

/* az utolsó UDP-feladó leírónként (halo.felado) */
#define MAX_FD 4096
static struct sockaddr_in feladok[MAX_FD];

void *aur_halo_tcp_kapcsolodik(aur_str *cim, int64_t port) {
    struct sockaddr_in sa;
    if (!cim_keszit(cim, port, &sa)) {
        char uz[400];
        snprintf(uz, sizeof uz, "a név nem oldható fel: %.300s", cim->data);
        return hiba_uz(uz);
    }
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    aur_blokkol_kezd();
    int rc = connect(s, (struct sockaddr *)&sa, sizeof sa);
    aur_blokkol_vege();
    if (rc != 0) {
        char hol[400];
        snprintf(hol, sizeof hol, "%.300s:%lld", cim->data, (long long)port);
        void *h = hiba("nem sikerült kapcsolódni", hol);
        close(s);
        return h;
    }
    int egy = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &egy, sizeof egy);
    return int_ok(s);
}

void *aur_halo_tcp_figyel(aur_str *cim, int64_t port) {
    struct sockaddr_in sa;
    if (!cim_keszit(cim, port, &sa)) return hiba_uz("a cím nem oldható fel");
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    int egy = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &egy, sizeof egy);
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(s, 64) != 0) {
        void *h = hiba("a port nem figyelhető", cim->data);
        close(s);
        return h;
    }
    return int_ok(s);
}

void *aur_halo_elfogad(int64_t s) {
    struct sockaddr_in sa;
    socklen_t h = sizeof sa;
    aur_blokkol_kezd();
    int k = accept4((int)s, (struct sockaddr *)&sa, &h, SOCK_CLOEXEC);
    aur_blokkol_vege();
    if (k < 0) return hiba("nem fogadható a kapcsolat", NULL);
    if (k < MAX_FD) feladok[k] = sa;
    return int_ok(k);
}

void *aur_halo_kuld(int64_t s, aur_bajtok *b) {
    int64_t kesz = 0;
    while (kesz < b->len) {
        aur_blokkol_kezd();
        ssize_t n = send((int)s, b->data + kesz, (size_t)(b->len - kesz), MSG_NOSIGNAL);
        aur_blokkol_vege();
        if (n < 0) {
            if (errno == EINTR) continue;
            return hiba("nem küldhető az adat", NULL);
        }
        kesz += n;
    }
    return semmi_ok();
}

/* legfeljebb max bájt; üres bájtsor: a másik fél lezárta a kapcsolatot */
void *aur_halo_fogad(int64_t s, int64_t max) {
    if (max <= 0) max = 65536;
    uint8_t *p = xmalloc((size_t)max);
    ssize_t n;
    do {
        aur_blokkol_kezd();
        n = recv((int)s, p, (size_t)max, 0);
        aur_blokkol_vege();
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        free(p);
        return hiba("nem fogadható az adat", NULL);
    }
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, p, n);
    free(p);
    return obj_ok(b);
}

void aur_halo_bezar(int64_t s) {
    if (s >= 0) close((int)s);
}

/* fogadás és küldés időkorlátja ezredmásodpercben (0: nincs) */
void *aur_halo_idokorlat(int64_t s, int64_t ms) {
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    if (setsockopt((int)s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) != 0 ||
        setsockopt((int)s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) != 0)
        return hiba("az időkorlát nem állítható be", NULL);
    return semmi_ok();
}

void *aur_halo_udp_nyit(aur_str *cim, int64_t port) {
    struct sockaddr_in sa;
    if (!cim_keszit(cim, port, &sa)) return hiba_uz("a cím nem oldható fel");
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    int egy = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &egy, sizeof egy);
    if (bind(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
        void *h = hiba("a cím nem köthető a sockethez", cim->data);
        close(s);
        return h;
    }
    return int_ok(s);
}

void *aur_halo_udp_kuld(int64_t s, aur_str *cim, int64_t port, aur_bajtok *b) {
    struct sockaddr_in sa;
    if (!cim_keszit(cim, port, &sa)) return hiba_uz("a cím nem oldható fel");
    if (sendto((int)s, b->data, (size_t)b->len, 0, (struct sockaddr *)&sa, sizeof sa) < 0)
        return hiba("a csomag nem küldhető el", cim->data);
    return semmi_ok();
}

void *aur_halo_udp_fogad(int64_t s, int64_t max) {
    if (max <= 0) max = 65536;
    uint8_t *p = xmalloc((size_t)max);
    struct sockaddr_in sa;
    socklen_t h = sizeof sa;
    aur_blokkol_kezd();
    ssize_t n = recvfrom((int)s, p, (size_t)max, 0, (struct sockaddr *)&sa, &h);
    aur_blokkol_vege();
    if (n < 0) {
        free(p);
        return hiba("nem jött csomag", NULL);
    }
    if (s >= 0 && s < MAX_FD) feladok[s] = sa;
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, p, n);
    free(p);
    return obj_ok(b);
}

/* ---- ICMP (ping) ----
 * Először ping-socket (SOCK_DGRAM / IPPROTO_ICMP: root nélkül is, ha a net.ipv4.ping_group_range
 * engedi; az azonosítót a kernel írja), különben nyers socket (root). A fogadás mindkét esetben
 * az ICMP-üzenetet adja (a nyers socket IP-fejlécét levágjuk); a TTL a halo.ttl(s)-sel kérdezhető. */
static unsigned char nyers_icmp[MAX_FD];
static unsigned char utolso_ttl[MAX_FD];

void *aur_halo_icmp_nyit(void) {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_ICMP);
    int nyers = 0;
    if (s < 0) {
        s = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC, IPPROTO_ICMP);
        nyers = 1;
    }
    if (s < 0) return hiba("nem nyitható ICMP-socket (root kell, vagy a net.ipv4.ping_group_range)", NULL);
    if (s >= MAX_FD) {
        close(s);
        return hiba_uz("túl sok nyitott socket");
    }
    int egy = 1;
    if (!nyers) setsockopt(s, IPPROTO_IP, IP_RECVTTL, &egy, sizeof egy);
    nyers_icmp[s] = (unsigned char)nyers;
    utolso_ttl[s] = 0;
    return int_ok(s);
}

void *aur_halo_icmp_kuld(int64_t s, aur_str *cim, aur_bajtok *b) {
    struct sockaddr_in sa;
    if (!cim_keszit(cim, 0, &sa)) return hiba_uz("a cím nem oldható fel");
    if (sendto((int)s, b->data, (size_t)b->len, 0, (struct sockaddr *)&sa, sizeof sa) < 0)
        return hiba("a csomag nem küldhető el", cim->data);
    return semmi_ok();
}

void *aur_halo_icmp_fogad(int64_t s, int64_t max) {
    if (max <= 0) max = 65536;
    uint8_t *p = xmalloc((size_t)max + 60);
    struct sockaddr_in sa;
    char ctl[64];
    struct iovec iov = {p, (size_t)max + 60};
    struct msghdr m = {.msg_name = &sa, .msg_namelen = sizeof sa, .msg_iov = &iov, .msg_iovlen = 1,
                       .msg_control = ctl, .msg_controllen = sizeof ctl};
    aur_blokkol_kezd();
    ssize_t n = recvmsg((int)s, &m, 0);
    aur_blokkol_vege();
    if (n < 0) {
        free(p);
        return hiba("nem jött válasz", NULL);
    }
    uint8_t *eleje = p;
    int ttl = 0;
    if (s >= 0 && s < MAX_FD && nyers_icmp[s]) {
        /* nyers socket: az IP-fejléc is benne van (IHL * 4 bájt) */
        size_t ihl = n > 0 ? (size_t)(p[0] & 15) * 4 : 0;
        if ((size_t)n < ihl) ihl = (size_t)n;
        ttl = n > 8 ? p[8] : 0;
        eleje += ihl;
        n -= (ssize_t)ihl;
    } else {
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_TTL) memcpy(&ttl, CMSG_DATA(c), sizeof ttl);
    }
    if (n > max) n = max;
    if (s >= 0 && s < MAX_FD) {
        feladok[s] = sa;
        utolso_ttl[s] = (unsigned char)ttl;
    }
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, eleje, n);
    free(p);
    return obj_ok(b);
}

/* az utolsó fogadott ICMP-üzenet TTL-je (0: ismeretlen) */
int64_t aur_halo_ttl(int64_t s) { return s >= 0 && s < MAX_FD ? utolso_ttl[s] : 0; }

/* az utolsó fogadott UDP-csomag (vagy az elfogadott kapcsolat) feladója: "cím:port" */
void *aur_halo_felado(int64_t s) {
    char ki[64] = "";
    if (s >= 0 && s < MAX_FD && feladok[s].sin_family == AF_INET) {
        char c[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &feladok[s].sin_addr, c, sizeof c);
        snprintf(ki, sizeof ki, "%s:%u", c, ntohs(feladok[s].sin_port));
    }
    return cstr_uj(ki);
}

void *aur_halo_szoras(int64_t s, int64_t igen) {
    int v = igen != 0;
    if (setsockopt((int)s, SOL_SOCKET, SO_BROADCAST, &v, sizeof v) != 0) return hiba("a szórás nem engedélyezhető", NULL);
    return semmi_ok();
}

void *aur_halo_eszkozhoz_kot(int64_t s, aur_str *felulet) {
    if (setsockopt((int)s, SOL_SOCKET, SO_BINDTODEVICE, felulet->data, (socklen_t)felulet->len) != 0)
        return hiba("a socket nem köthető a felülethez", felulet->data);
    return semmi_ok();
}

/* ---- felületek ---- */

static int ifreq_keszit(struct ifreq *r, aur_str *nev) {
    memset(r, 0, sizeof *r);
    if (nev->len <= 0 || nev->len >= IFNAMSIZ) return 0;
    memcpy(r->ifr_name, nev->data, (size_t)nev->len);
    return 1;
}

static void *jelzok_valt(aur_str *nev, int fel) {
    struct ifreq r;
    if (!ifreq_keszit(&r, nev)) return hiba_uz("érvénytelen felületnév");
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    void *e = NULL;
    if (ioctl(s, SIOCGIFFLAGS, &r) != 0) e = hiba("nincs ilyen hálózati felület", nev->data);
    else {
        if (fel) r.ifr_flags |= IFF_UP | IFF_RUNNING;
        else r.ifr_flags &= ~IFF_UP;
        if (ioctl(s, SIOCSIFFLAGS, &r) != 0) e = hiba("a felület állapota nem változtatható", nev->data);
    }
    close(s);
    return e ? e : semmi_ok();
}

void *aur_halo_felulet_fel(aur_str *nev) { return jelzok_valt(nev, 1); }
void *aur_halo_felulet_le(aur_str *nev) { return jelzok_valt(nev, 0); }

/* halo.cim_beallit("eth0", "10.0.2.15", 24) */
void *aur_halo_cim_beallit(aur_str *nev, aur_str *cim, int64_t elotag) {
    struct ifreq r;
    if (!ifreq_keszit(&r, nev)) return hiba_uz("érvénytelen felületnév");
    if (elotag < 0 || elotag > 32) return hiba_uz("az előtag hossza 0 … 32");
    struct sockaddr_in *sa = (struct sockaddr_in *)&r.ifr_addr;
    sa->sin_family = AF_INET;
    if (inet_pton(AF_INET, cim->data, &sa->sin_addr) != 1) return hiba_uz("nem IPv4-cím");
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    void *e = NULL;
    if (ioctl(s, SIOCSIFADDR, &r) != 0) e = hiba("a cím nem állítható be", nev->data);
    else {
        sa->sin_addr.s_addr = elotag ? htonl(0xffffffffu << (32 - elotag)) : 0;
        if (ioctl(s, SIOCSIFNETMASK, &r) != 0) e = hiba("a hálózati maszk nem állítható be", nev->data);
    }
    close(s);
    return e ? e : semmi_ok();
}

/* alapértelmezett útvonal az átjárón át */
void *aur_halo_ut_beallit(aur_str *atjaro) {
    struct rtentry rt;
    memset(&rt, 0, sizeof rt);
    struct sockaddr_in *gw = (struct sockaddr_in *)&rt.rt_gateway;
    gw->sin_family = AF_INET;
    if (inet_pton(AF_INET, atjaro->data, &gw->sin_addr) != 1) return hiba_uz("nem IPv4-cím");
    ((struct sockaddr_in *)&rt.rt_dst)->sin_family = AF_INET;
    ((struct sockaddr_in *)&rt.rt_genmask)->sin_family = AF_INET;
    rt.rt_flags = RTF_UP | RTF_GATEWAY;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    int rc = ioctl(s, SIOCADDRT, &rt);
    void *e = (rc != 0 && errno != EEXIST) ? hiba("az útvonal nem állítható be", atjaro->data) : NULL;
    close(s);
    return e ? e : semmi_ok();
}

/* a felületek nevei (a loopback is) */
void *aur_halo_feluletek(void) {
    struct if_nameindex *ni = if_nameindex();
    aur_list *out = aur_list_new(&aur_list_obj_type, 4);
    for (struct if_nameindex *p = ni; p && p->if_index; p++) aur_list_push(out, (int64_t)(intptr_t)cstr_uj(p->if_name));
    if (ni) if_freenameindex(ni);
    return out;
}

/* a felület hardvercíme (6 bájt) */
void *aur_halo_mac(aur_str *nev) {
    struct ifreq r;
    if (!ifreq_keszit(&r, nev)) return hiba_uz("érvénytelen felületnév");
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return hiba("nem nyitható socket", NULL);
    int rc = ioctl(s, SIOCGIFHWADDR, &r);
    close(s);
    if (rc != 0) return hiba("nincs ilyen hálózati felület", nev->data);
    aur_bajtok *b = aur_bajtok_uj();
    aur_bajtok_hozzaad(b, r.ifr_hwaddr.sa_data, 6);
    return obj_ok(b);
}

/* a felület IPv4-címe ("" ha nincs) */
void *aur_halo_felulet_cime(aur_str *nev) {
    struct ifreq r;
    if (!ifreq_keszit(&r, nev)) return cstr_uj("");
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return cstr_uj("");
    int rc = ioctl(s, SIOCGIFADDR, &r);
    close(s);
    if (rc != 0) return cstr_uj("");
    char ki[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr, ki, sizeof ki);
    return cstr_uj(ki);
}
