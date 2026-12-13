#ifndef LOGOS_COMPAT_H
#define LOGOS_COMPAT_H

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
  #define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* ---- Alignment ---- */
#if defined(_MSC_VER)
  #define LOGOS_ALIGNAS(n) __declspec(align(n))
#else
  #define LOGOS_ALIGNAS(n) _Alignas(n)
#endif

/* ---- Bit intrinsics ---- */
#if defined(_MSC_VER)
  #include <intrin.h>
  static inline int logos_clz64(uint64_t x) {
      unsigned long idx = 0;
      if (x == 0ULL) return 64;
      #if defined(_M_X64) || defined(_M_ARM64)
          _BitScanReverse64(&idx, x);
          return (int)(63u - idx);
      #else
          uint32_t hi = (uint32_t)(x >> 32);
          if (hi != 0u) {
              _BitScanReverse(&idx, hi);
              return (int)(31u - idx);
          }
          _BitScanReverse(&idx, (uint32_t)x);
          return (int)(63u - idx);
      #endif
  }
  static inline int logos_popcount32(uint32_t x) {
      x = x - ((x >> 1) & 0x55555555u);
      x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
      return (int)((((x + (x >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
  }
  static inline uint32_t logos_bswap32(uint32_t x) { return (uint32_t)_byteswap_ulong((unsigned long)x); }
  static inline uint64_t logos_bswap64(uint64_t x) { return (uint64_t)_byteswap_uint64((unsigned __int64)x); }
#else
  static inline int logos_clz64(uint64_t x) {
      return (x == 0ULL) ? 64 : __builtin_clzll(x);
  }
  static inline int logos_popcount32(uint32_t x) {
      return __builtin_popcount(x);
  }
  static inline uint32_t logos_bswap32(uint32_t x) { return __builtin_bswap32(x); }
  static inline uint64_t logos_bswap64(uint64_t x) { return __builtin_bswap64(x); }
#endif

/* ---- Portable Monotonic Clock, Binary Stdio, and Threads ---- */
#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <process.h>
  #include <io.h>
  #include <fcntl.h>
  #include <stdio.h>

  static inline void logos_set_binary_stdio(void) {
      (void)_setmode(_fileno(stdin),  _O_BINARY);
      (void)_setmode(_fileno(stdout), _O_BINARY);
  }

  static inline double logos_now_sec(void) {
      static LARGE_INTEGER freq = {0};
      LARGE_INTEGER now;
      if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
      QueryPerformanceCounter(&now);
      return (double)now.QuadPart / (double)freq.QuadPart;
  }

  typedef SRWLOCK            logos_mutex_t;
  typedef CONDITION_VARIABLE logos_cond_t;
  typedef HANDLE             logos_thread_t;

  typedef struct {
      void *(*fn)(void *);
      void *arg;
  } logos_win_trampoline_t;

  static unsigned __stdcall logos_win_thread_entry(void *p) {
      logos_win_trampoline_t t = *(logos_win_trampoline_t *)p;
      HeapFree(GetProcessHeap(), 0, p);
      (void)t.fn(t.arg);
      return 0u;
  }

  static inline void logos_mutex_init(logos_mutex_t *m)    { InitializeSRWLock(m); }
  static inline void logos_mutex_destroy(logos_mutex_t *m) { (void)m; }
  static inline void logos_mutex_lock(logos_mutex_t *m)    { AcquireSRWLockExclusive(m); }
  static inline void logos_mutex_unlock(logos_mutex_t *m)  { ReleaseSRWLockExclusive(m); }

  static inline void logos_cond_init(logos_cond_t *c)      { InitializeConditionVariable(c); }
  static inline void logos_cond_destroy(logos_cond_t *c)   { (void)c; }
  static inline void logos_cond_wait(logos_cond_t *c, logos_mutex_t *m) {
      (void)SleepConditionVariableSRW(c, m, INFINITE, 0);
  }
  static inline void logos_cond_signal(logos_cond_t *c)    { WakeConditionVariable(c); }
  static inline void logos_cond_broadcast(logos_cond_t *c) { WakeAllConditionVariable(c); }

  static inline int logos_thread_create(logos_thread_t *th, void *(*fn)(void *), void *arg) {
      logos_win_trampoline_t *t = (logos_win_trampoline_t *)HeapAlloc(GetProcessHeap(), 0, sizeof(*t));
      if (!t) return -1;
      t->fn = fn;
      t->arg = arg;
      uintptr_t h = _beginthreadex(NULL, 0, logos_win_thread_entry, t, 0, NULL);
      if (h == 0) {
          HeapFree(GetProcessHeap(), 0, t);
          return -1;
      }
      *th = (HANDLE)h;
      return 0;
  }
  static inline void logos_thread_join(logos_thread_t th) {
      if (th) {
          WaitForSingleObject(th, INFINITE);
          CloseHandle(th);
      }
  }
#else
  #include <time.h>
  #include <pthread.h>

  static inline void logos_set_binary_stdio(void) {}

  static inline double logos_now_sec(void) {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
  }

  typedef pthread_mutex_t logos_mutex_t;
  typedef pthread_cond_t  logos_cond_t;
  typedef pthread_t       logos_thread_t;

  static inline void logos_mutex_init(logos_mutex_t *m)    { pthread_mutex_init(m, NULL); }
  static inline void logos_mutex_destroy(logos_mutex_t *m) { pthread_mutex_destroy(m); }
  static inline void logos_mutex_lock(logos_mutex_t *m)    { pthread_mutex_lock(m); }
  static inline void logos_mutex_unlock(logos_mutex_t *m)  { pthread_mutex_unlock(m); }

  static inline void logos_cond_init(logos_cond_t *c)      { pthread_cond_init(c, NULL); }
  static inline void logos_cond_destroy(logos_cond_t *c)   { pthread_cond_destroy(c); }
  static inline void logos_cond_wait(logos_cond_t *c, logos_mutex_t *m) { pthread_cond_wait(c, m); }
  static inline void logos_cond_signal(logos_cond_t *c)    { pthread_cond_signal(c); }
  static inline void logos_cond_broadcast(logos_cond_t *c) { pthread_cond_broadcast(c); }

  static inline int logos_thread_create(logos_thread_t *th, void *(*fn)(void *), void *arg) {
      return pthread_create(th, NULL, fn, arg);
  }
  static inline void logos_thread_join(logos_thread_t th) {
      pthread_join(th, NULL);
  }
#endif

#endif /* LOGOS_COMPAT_H */
