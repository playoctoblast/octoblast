// ps4/src/cxa_thread_atexit.cpp -- __cxa_thread_atexit_impl for the OpenOrbis toolchain (PS4-1 link audit, report MF2).
//
// libc++abi's __cxa_thread_atexit (libc++.a, cxa_thread_atexit.cpp) calls __cxa_thread_atexit_impl when it exists
// (weak) and otherwise falls back to a version that needs the symbol at link time; the OpenOrbis libc does not
// provide it. Shared code reaches it through any thread_local object with a destructor, e.g.
// app20/app/settings_store.cpp:76 `thread_local fs::path t_text_at;`. This pthread-key based implementation needs no
// shared edit: dtors registered by a thread run in reverse order when that thread exits (pthread key destructor);
// dtors registered while they run are run as well. A thread that is never joined/exited (the main thread when main
// returns) does not run its list: the key destructor is not invoked for it; the process is going away anyway.
// Define BLT2_PS4_CXA_TEST_NAME=<name> only for the host unit test (ps4/tests/cxa_thread_atexit_test.cpp).
#include <pthread.h>
#include <cstdlib>

namespace {
struct Node { void (*dtor)(void*); void* obj; Node* next; };
pthread_key_t g_key;
pthread_once_t g_once = PTHREAD_ONCE_INIT;

void run_all(void* head) {
    // the key's value is cleared by the runtime before this call; re-arm it so late registrations are found again
    Node* n = static_cast<Node*>(head);
    while (n) {
        pthread_setspecific(g_key, nullptr);
        Node* cur = n;
        n = n->next;
        cur->dtor(cur->obj);
        std::free(cur);
        Node* added = static_cast<Node*>(pthread_getspecific(g_key));  // registered by the dtor just run
        if (added) {
            // newest first, ahead of what is still pending
            Node* tail = added;
            while (tail->next) tail = tail->next;
            tail->next = n;
            n = added;
        }
    }
    pthread_setspecific(g_key, nullptr);
}
void make_key() { pthread_key_create(&g_key, run_all); }
}  // namespace

#ifdef BLT2_PS4_CXA_TEST_NAME
extern "C" int BLT2_PS4_CXA_TEST_NAME(void (*dtor)(void*), void* obj, void* /*dso*/)
#else
extern "C" int __cxa_thread_atexit_impl(void (*dtor)(void*), void* obj, void* /*dso*/)
#endif
{
    pthread_once(&g_once, make_key);
    Node* n = static_cast<Node*>(std::malloc(sizeof(Node)));
    if (!n) return -1;
    n->dtor = dtor;
    n->obj = obj;
    n->next = static_cast<Node*>(pthread_getspecific(g_key));
    if (pthread_setspecific(g_key, n) != 0) { std::free(n); return -1; }
    return 0;
}
