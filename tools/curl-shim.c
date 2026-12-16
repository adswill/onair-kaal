// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// What tools/ffmpeg-audio-only.sh links FFmpeg's libcurl protocol to in place of libcurl: each function finds the system's own libcurl when the
// first web stream needs it. So a package neither ships libcurl nor refuses to start on a system without one, and https uses the system's own TLS and
// certificates. FFmpeg asks for 7.88; what it uses of that is bridged here for 7.71 and newer (Ubuntu 22.04 has 7.81). Without any the version reported here
// lacks thread safety, at which FFmpeg says "not implemented".
#define CURL_DISABLE_TYPECHECK
#define CURL_NO_OLDIES
#include <curl/curl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <string.h>

// The header's macros of the same names
#undef curl_easy_setopt
#undef curl_easy_getinfo
#undef curl_multi_setopt
#undef curl_share_setopt

#define CALLS(X) \
    X(void, curl_easy_cleanup, (CURL * a), (a), ) \
    X(CURL*, curl_easy_init, (void), (), 0) \
    X(CURLcode, curl_easy_pause, (CURL * a, int b), (a, b), CURLE_FAILED_INIT) \
    X(const char*, curl_easy_strerror, (CURLcode a), (a), "no libcurl") \
    X(void, curl_free, (void* a), (a), ) \
    X(void, curl_global_cleanup, (void), (), ) \
    X(CURLcode, curl_global_init, (long a), (a), CURLE_OK) \
    X(CURLMcode, curl_multi_add_handle, (CURLM * a, CURL * b), (a, b), CURLM_INTERNAL_ERROR) \
    X(CURLMcode, curl_multi_cleanup, (CURLM * a), (a), CURLM_OK) \
    X(CURLMsg*, curl_multi_info_read, (CURLM * a, int* b), (a, b), 0) \
    X(CURLM*, curl_multi_init, (void), (), 0) \
    X(CURLMcode, curl_multi_perform, (CURLM * a, int* b), (a, b), CURLM_INTERNAL_ERROR) \
    X(CURLMcode, curl_multi_poll, (CURLM * a, struct curl_waitfd * b, unsigned int c, int d, int* e), (a, b, c, d, e), CURLM_INTERNAL_ERROR) \
    X(CURLMcode, curl_multi_remove_handle, (CURLM * a, CURL * b), (a, b), CURLM_INTERNAL_ERROR) \
    X(const char*, curl_multi_strerror, (CURLMcode a), (a), "no libcurl") \
    X(CURLMcode, curl_multi_wakeup, (CURLM * a), (a), CURLM_INTERNAL_ERROR) \
    X(CURLSHcode, curl_share_cleanup, (CURLSH * a), (a), CURLSHE_OK) \
    X(CURLSH*, curl_share_init, (void), (), 0) \
    X(struct curl_slist*, curl_slist_append, (struct curl_slist * a, const char* b), (a, b), 0) \
    X(void, curl_slist_free_all, (struct curl_slist * a), (a), ) \
    X(CURLU*, curl_url, (void), (), 0) \
    X(void, curl_url_cleanup, (CURLU * a), (a), ) \
    X(CURLUcode, curl_url_get, (const CURLU* a, CURLUPart b, char** c, unsigned int d), (a, b, c, d), CURLUE_OUT_OF_MEMORY) \
    X(CURLUcode, curl_url_set, (CURLU * a, CURLUPart b, const char* c, unsigned int d), (a, b, c, d), CURLUE_OUT_OF_MEMORY)

#define POINTER(ret, name, args, pass, none) static ret(*p_##name) args;
CALLS(POINTER)
static CURLcode (*p_easy_setopt)(CURL*, CURLoption, ...);
static CURLcode (*p_easy_getinfo)(CURL*, CURLINFO, ...);
static CURLMcode (*p_multi_setopt)(CURLM*, CURLMoption, ...);
static CURLSHcode (*p_share_setopt)(CURLSH*, CURLSHoption, ...);
static curl_version_info_data* (*p_version_info)(CURLversion);

static int usable, old;   // old: before 7.85, no CURLOPT_PROTOCOLS_STR and no promise that the set-up is safe between threads
static curl_version_info_data oldInfo;
static void load(void) {
    static const char* const names[] = {
#ifdef __APPLE__
        "/usr/lib/libcurl.4.dylib",
#else
        "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl-nss.so.4", "libcurl.so",
#endif
    };
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        void* lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (!lib) continue;
        int all = 1;
#define FIND(ret, name, args, pass, none) all &= (p_##name = (ret(*) args)dlsym(lib, #name)) != 0;
        CALLS(FIND)
        all &= (p_easy_setopt = (CURLcode(*)(CURL*, CURLoption, ...))dlsym(lib, "curl_easy_setopt")) != 0;
        all &= (p_easy_getinfo = (CURLcode(*)(CURL*, CURLINFO, ...))dlsym(lib, "curl_easy_getinfo")) != 0;
        all &= (p_multi_setopt = (CURLMcode(*)(CURLM*, CURLMoption, ...))dlsym(lib, "curl_multi_setopt")) != 0;
        all &= (p_share_setopt = (CURLSHcode(*)(CURLSH*, CURLSHoption, ...))dlsym(lib, "curl_share_setopt")) != 0;
        all &= (p_version_info = (curl_version_info_data * (*)(CURLversion)) dlsym(lib, "curl_version_info")) != 0;
        if (all && p_version_info(CURLVERSION_NOW)->version_num >= 0x074700) {
            usable = 1;
            if (p_version_info(CURLVERSION_NOW)->version_num < 0x075500) {
                old = 1;
                p_curl_global_init(CURL_GLOBAL_DEFAULT);   // here, where only one thread is: every later call only counts
                oldInfo = *p_version_info(CURLVERSION_NOW);
                oldInfo.features |= CURL_VERSION_THREADSAFE;
            }
            return;
        }
        dlclose(lib);
    }
}
static int ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, load);
    return usable;
}

#define CALL(ret, name, args, pass, none) ret name args { if (!ready()) return none; return p_##name pass; }
CALLS(CALL)

// The one argument after the option is a long, a pointer or a curl_off_t: 8 bytes, passed alike, on every system this is built for.
_Static_assert(sizeof(long) == 8 && sizeof(void*) == 8 && sizeof(curl_off_t) == 8, "64 bit only");
#define ONE(last) va_list l; va_start(l, last); void* v = va_arg(l, void*); va_end(l)
CURLcode curl_easy_setopt(CURL* a, CURLoption o, ...) {
    ONE(o);
    if (!ready()) return CURLE_FAILED_INIT;
    if (old && (o == CURLOPT_PROTOCOLS_STR || o == CURLOPT_REDIR_PROTOCOLS_STR)) {   // a list of names; before 7.85 a number with a bit for each (http 1, https 2)
        const char* s = (const char*)v;
        long bits = strstr(s, "https") ? 2 : 0;
        for (const char* p = s; (p = strstr(p, "http")); p += 4) if (p[4] != 's') bits |= 1;
        return p_easy_setopt(a, (CURLoption)(o == CURLOPT_PROTOCOLS_STR ? 181 : 182), bits);
    }
    return p_easy_setopt(a, o, v);
}
CURLcode curl_easy_getinfo(CURL* a, CURLINFO o, ...) { ONE(o); return ready() ? p_easy_getinfo(a, o, v) : CURLE_FAILED_INIT; }
CURLMcode curl_multi_setopt(CURLM* a, CURLMoption o, ...) { ONE(o); return ready() ? p_multi_setopt(a, o, v) : CURLM_INTERNAL_ERROR; }
CURLSHcode curl_share_setopt(CURLSH* a, CURLSHoption o, ...) { ONE(o); return ready() ? p_share_setopt(a, o, v) : CURLSHE_NOT_BUILT_IN; }
curl_version_info_data* curl_version_info(CURLversion a) {
    static const char* const none[] = {0};
    static curl_version_info_data d;
    if (ready()) return old ? &oldInfo : p_version_info(a);
    d.version = "0";
    d.protocols = none;
    return &d;
}
