// Host unit test of ps4/src/libc_env.c ([3.7 X-KONSOL H-128]): one thread reads variables while another sets and clears them.
//   R="-D__wrap_getenv=t_getenv -D__wrap_setenv=t_setenv -D__wrap_unsetenv=t_unsetenv -D__wrap_putenv=t_putenv"
//   clang -g -fsanitize=address $R -c ps4/src/libc_env.c -o env.o
//   clang++ -std=c++17 -g -fsanitize=address ps4/tests/libc_env_test.cpp env.o -o libc_env_test && ./libc_env_test
// With the argument "bare" the reader and the writer call the unlocked model itself: the address sanitizer stops it (what the wrap is for).
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern "C" {
char* t_getenv(const char*);
int t_setenv(const char*, const char*, int);
int t_unsetenv(const char*);
int t_putenv(char*);

// musl's shape: a realloc'ed table of "NAME=value" strings, freed as they are replaced, no lock anywhere
static char** g_env;
static size_t g_n;
static size_t find(const char* name) {
    const size_t l = std::strlen(name);
    for (size_t i = 0; i < g_n; ++i)
        if (std::strncmp(g_env[i], name, l) == 0 && g_env[i][l] == '=') return i;
    return g_n;
}
char* __real_getenv(const char* name) {
    const size_t i = find(name);
    return i == g_n ? nullptr : g_env[i] + std::strlen(name) + 1;
}
int __real_unsetenv(const char* name) {
    const size_t i = find(name);
    if (i == g_n) return 0;
    std::free(g_env[i]);
    for (size_t k = i + 1; k < g_n; ++k) g_env[k - 1] = g_env[k];
    --g_n;
    return 0;
}
int __real_setenv(const char* name, const char* value, int overwrite) {
    const size_t i = find(name);
    if (i != g_n && !overwrite) return 0;
    const std::string s = std::string(name) + "=" + value;
    if (i != g_n) {
        char* old = g_env[i];
        g_env[i] = strdup(s.c_str());
        std::free(old);
        return 0;
    }
    g_env = static_cast<char**>(std::realloc(g_env, (g_n + 1) * sizeof(char*)));
    g_env[g_n++] = strdup(s.c_str());
    return 0;
}
int __real_putenv(char* s) {
    const char* eq = std::strchr(s, '=');
    return eq ? __real_setenv(std::string(s, size_t(eq - s)).c_str(), eq + 1, 1) : -1;
}
}

int main(int argc, char** argv) {
    const bool bare = argc > 1 && std::string(argv[1]) == "bare";
    auto get = bare ? __real_getenv : t_getenv;
    auto set = bare ? __real_setenv : t_setenv;
    auto unset = bare ? __real_unsetenv : t_unsetenv;
    int fails = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) { std::printf("FAIL: %s\n", what); ++fails; }
    };
    set("STAY", "here", 1);
    const char* first = get("STAY");
    check(first && !std::strcmp(first, "here"), "a set variable is read");
    check(get("NOT_SET") == nullptr, "an unset variable is null");
    set("STAY", "other", 0);
    check(!std::strcmp(get("STAY"), "here"), "overwrite 0 keeps the value");
    if (!bare) {
        set("STAY", "changed", 1);
        check(!std::strcmp(first, "here"), "a pointer given before a change stays good");
        check(!std::strcmp(get("STAY"), "changed"), "the change is read");
        set("STAY", "here", 1);
        check(get("STAY") == first, "a value seen before is not kept twice");
        char p[] = "PUT=1";
        t_putenv(p);
        check(get("PUT") && !std::strcmp(get("PUT"), "1"), "putenv");
    }
    std::atomic<bool> stop{false};
    std::atomic<long> reads{0}, wrong{0};
    std::vector<std::thread> r;
    for (int t = 0; t < 2; ++t)
        r.emplace_back([&] {
            while (!stop) {
                const char* a = get("STAY");
                if (!a || std::strcmp(a, "here") != 0) ++wrong;
                const char* b = get("NDS_WMNET_TICKET");
                if (b && std::strncmp(b, "ticket-", 7) != 0) ++wrong;
                ++reads;
            }
        });
    for (int i = 0; i < 4000; ++i) {
        for (int k = 0; k < 40; ++k) set(("K" + std::to_string(k)).c_str(), std::to_string(i).c_str(), 1);
        set("NDS_WMNET_TICKET", ("ticket-" + std::to_string(i % 50)).c_str(), 1);
        for (int k = 0; k < 40; ++k) unset(("K" + std::to_string(k)).c_str());
        unset("NDS_WMNET_TICKET");
    }
    stop = true;
    for (auto& t : r) t.join();
    check(reads > 0 && wrong == 0, "every read during the changes was whole");
    std::printf("libc_env_test: %ld reads beside 4000 rounds of changes, %d failure(s)\n", reads.load(), fails);
    return fails ? 1 : 0;
}
