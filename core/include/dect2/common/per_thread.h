// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// perThread<T, Tag>(): one T for every thread and Tag, made on first use and destroyed when the thread ends. Use it instead of `thread_local T` for
// a T with a destructor (vector, map): with MinGW such an object is destroyed after its memory has been freed, and the program crashes when the
// thread ends (heap corruption, 0xc0000374). There the object lives on the heap and a pthread key deletes it.
#pragma once
#ifdef __MINGW32__
#include <pthread.h>
#endif

namespace dect2 {
template <class T, class Tag>
T& perThread() {
#ifdef __MINGW32__
    static const pthread_key_t key = [] { pthread_key_t k; pthread_key_create(&k, [](void* p) { delete static_cast<T*>(p); }); return k; }();
    T* p = static_cast<T*>(pthread_getspecific(key));
    if (!p) { p = new T(); pthread_setspecific(key, p); }
    return *p;
#else
    static thread_local T t;
    return t;
#endif
}
}  // namespace dect2
