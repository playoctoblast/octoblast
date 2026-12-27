/* ps4/src/libc_dns.c -- PS4-6: host-name resolution through the system's sceNetResolver (PS4 only).
 *
 * The toolchain's musl getaddrinfo() does its own DNS over sockets from /etc/resolv.conf and gets the servers from
 * sceNetGetDnsInfo; on the console the first lookup of a NAME crashed the process (probe_sys step net-dns, "it crashed the
 * previous launch", docs/evidence/ps4_s8_20261109/probe_sys.log). Numeric lookups work (AI_NUMERICHOST: 127.0.0.1 and a LAN
 * address, 0.0 ms). The shared code resolves names in app/net_sock.cpp:214 (lobby / internet-room server address typed by
 * the user) and wp2/net_src/wm_net.cpp:209 (relay address), so a name must resolve without the musl resolver.
 *
 * __wrap_getaddrinfo: a numeric host, or no host (passive), goes to the real getaddrinfo exactly as before; "localhost" is
 * answered locally (127.0.0.1); any other name goes to sceNetResolverStartNtoa (IPv4 only: the PS4 rooms are IPv4).
 * The result is ONE malloc block (addrinfo + sockaddr_in) tagged through ai_canonname, which __wrap_freeaddrinfo frees
 * itself; every other pointer goes to the real freeaddrinfo. __wrap_gethostbyname answers through the same path from a
 * thread-local static (nothing in the shared code uses it; wrapped so a stray call cannot reach the crashing resolver).
 * Link with --wrap=getaddrinfo --wrap=freeaddrinfo --wrap=gethostbyname and -lSceNet (ps4_use_libc_shims()).
 * Console steps that verify it: docs/v35/PS4-6.md section "Console steps". */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include <orbis/Net.h>

extern int __real_getaddrinfo(const char*, const char*, const struct addrinfo*, struct addrinfo**);
extern void __real_freeaddrinfo(struct addrinfo*);

static char g_ours_tag;   /* ai_canonname of every block this file made */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_pool = -1;   /* sceNetPool id for the resolver, created at the first name */
/* PS4-8 round 1: libSceNet is not loaded at process start (the 0101 crash: PRX_NOT_RESOLVED_FUNCTION in sceNetInit). The
 * host loads the NET sysmodule and runs sceNetInit (main_ps4.cpp load_net) and then says so here; until then a name is
 * answered EAI_FAIL instead of calling into a missing module. */
static volatile int g_net_ready = 0;
void ps4_dns_set_net_ready(int ready) { g_net_ready = ready; }

/* a numeric IPv4 address or a name made only of digits and dots is not a name (the real getaddrinfo handles it) */
static int ps4_is_numeric_v4(const char* h) {
    struct in_addr a;
    return inet_pton(AF_INET, h, &a) == 1;
}

/* name -> IPv4 address in network order; 0 = ok, else an EAI_* code */
static int ps4_resolve(const char* name, uint32_t* out_be) {
    if (strcmp(name, "localhost") == 0) { *out_be = htonl(INADDR_LOOPBACK); return 0; }
    if (!g_net_ready) return EAI_FAIL;   /* no NET module (yet): never call libSceNet */
    pthread_mutex_lock(&g_lock);
    int rc = EAI_FAIL;
    if (g_pool < 0) {
        g_pool = sceNetPoolCreate("blt2_dns", 16 * 1024, 0);
    }
    if (g_pool >= 0) {
        OrbisNetId rid = sceNetResolverCreate("blt2", g_pool, 0);
        if (rid >= 0) {
            OrbisNetInAddr a;
            memset(&a, 0, sizeof a);
            /* timeout 0 / retry 0 = the system defaults */
            int r = sceNetResolverStartNtoa(rid, name, &a, 0, 0, 0);
            if (r == 0) { memcpy(out_be, &a, sizeof *out_be); rc = 0; }
            else rc = EAI_NONAME;
            sceNetResolverDestroy(rid);
        } else rc = EAI_AGAIN;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int __wrap_getaddrinfo(const char* host, const char* serv, const struct addrinfo* hints, struct addrinfo** res) {
    if (host == NULL || host[0] == 0 || ps4_is_numeric_v4(host)) return __real_getaddrinfo(host, serv, hints, res);
    int flags = hints ? hints->ai_flags : 0;
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    if (flags & AI_NUMERICHOST) return EAI_NONAME;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    unsigned port = 0;
    if (serv && serv[0]) {   /* numeric ports only: no services database on the console */
        char* end = NULL;
        unsigned long p = strtoul(serv, &end, 10);
        if (*end != 0 || p > 65535) return EAI_SERVICE;
        port = (unsigned)p;
    }
    uint32_t be = 0;
    int rc = ps4_resolve(host, &be);
    if (rc != 0) return rc;
    struct blk { struct addrinfo ai; struct sockaddr_in sin; };
    struct blk* b = (struct blk*)calloc(1, sizeof *b);
    if (!b) return EAI_MEMORY;
    b->sin.sin_family = AF_INET;
    b->sin.sin_port = htons((uint16_t)port);
    memcpy(&b->sin.sin_addr, &be, 4);
    b->ai.ai_family = AF_INET;
    b->ai.ai_socktype = socktype ? socktype : SOCK_STREAM;
    b->ai.ai_protocol = protocol;
    b->ai.ai_addrlen = sizeof b->sin;
    b->ai.ai_addr = (struct sockaddr*)&b->sin;
    b->ai.ai_canonname = &g_ours_tag;
    b->ai.ai_next = NULL;
    *res = &b->ai;
    return 0;
}

void __wrap_freeaddrinfo(struct addrinfo* ai) {
    if (ai && ai->ai_canonname == &g_ours_tag) { free(ai); return; }   /* ours: one block, never chained */
    __real_freeaddrinfo(ai);
}

struct hostent* __wrap_gethostbyname(const char* name) {
    static __thread struct hostent h;
    static __thread char* addrs[2];
    static __thread uint32_t addr;
    static __thread char nm[256];
    static __thread char* noalias[1] = { NULL };
    uint32_t be = 0;
    if (!name) return NULL;
    if (ps4_is_numeric_v4(name)) { inet_pton(AF_INET, name, &be); }
    else if (ps4_resolve(name, &be) != 0) return NULL;
    addr = be;
    strncpy(nm, name, sizeof nm - 1);
    addrs[0] = (char*)&addr;
    addrs[1] = NULL;
    h.h_name = nm;
    h.h_aliases = noalias;
    h.h_addrtype = AF_INET;
    h.h_length = 4;
    h.h_addr_list = addrs;
    return &h;
}
