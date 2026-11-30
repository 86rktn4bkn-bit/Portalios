// Portalios : construction LOCALE de la runtime sur Linux x86_64, pour tester le
// chemin Windows sans Mac ni iPhone. Jamais utilisé par les builds macOS/iOS.
// Inclus par -include ; les en-têtes Apple manquants sont des imitations à côté.
#pragma once
#define _GNU_SOURCE 1
#undef linux
#include <time.h>
#include <stdint.h>
#include <pthread.h>
#include <sys/stat.h>
#define st_mtimespec st_mtim
#define st_atimespec st_atim
#define st_ctimespec st_ctim
#define st_birthtimespec st_ctim
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
#define CLOCK_MONOTONIC_RAW_APPROX CLOCK_MONOTONIC
static inline uint64_t clock_gettime_nsec_np(clockid_t clock) {
    struct timespec t; clock_gettime(clock, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static inline int pthread_cond_timedwait_relative_np(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *rel) {
    struct timespec now; clock_gettime(CLOCK_REALTIME, &now);
    now.tv_sec += rel->tv_sec; now.tv_nsec += rel->tv_nsec;
    if (now.tv_nsec >= 1000000000) { now.tv_sec++; now.tv_nsec -= 1000000000; }
    return pthread_cond_timedwait(c, m, &now);
}
#define QOS_CLASS_USER_INTERACTIVE 0
#define QOS_CLASS_USER_INITIATED 0
#define QOS_CLASS_DEFAULT 0
#define QOS_CLASS_UTILITY 0
#define QOS_CLASS_BACKGROUND 0
static inline int pthread_set_qos_class_self_np(int q, int p) { (void)q; (void)p; return 0; }
#define pthread_threadid_np(t, id) (*(id) = (uint64_t)gettid(), 0)
#define MNT_RDONLY 1
#define st_flags st_mode
#define SO_NOSIGPIPE 0
#define MSG_NOSIGNAL_ 0
#include <sys/syscall.h>
#include <unistd.h>
static inline int pthread_main_np(void) { return getpid() == (pid_t)syscall(SYS_gettid); }
#define pthread_attr_set_qos_class_np(a, q, p) 0
#define pthread_setname_np(name) pthread_setname_np(pthread_self(), name)
#define ENOATTR 1093
#define EPROCLIM 1067
#define EBADEXEC 1085
#define EBADARCH 1086
#define ESHLIBVERS 1087
#define EBADMACHO 1088
#define ENEEDAUTH 1081
#define EAUTH 1080
#define EFTYPE 1079
#define ENOPOLICY 1103
#define EPWROFF 1082
#define EDEVERR 1083
#define EQFULL 1106
#define ERPCMISMATCH 1073
#define EPROGUNAVAIL 1074
#define EPROGMISMATCH 1075
#define EPROCUNAVAIL 1076
#define ENOTSUP_ 1045
#define _PC_CASE_SENSITIVE (-1)
#define MNT_NOSUID 2
#define MNT_NODEV 16
#define MNT_NOEXEC 4
#define MNT_SYNCHRONOUS 8
#define MNT_NOATIME 1024
#define MNT_NODIRATIME 2048
#define MNT_RELATIME 4096
#define MNT_LOCAL 4096
#define GL_GLEXT_PROTOTYPES 1
typedef void *CGLContextObj;
static inline CGLContextObj CGLGetCurrentContext(void) { return (void *)1; }
#define EBADRPC 1072
#include <sys/vfs.h>
typedef void *CGLShareGroupObj;
static inline CGLShareGroupObj CGLGetShareGroup(CGLContextObj c) { return c; }
typedef signed char BOOL;
#define TCP_KEEPALIVE TCP_KEEPIDLE
#include <netinet/tcp.h>
#define EAI_BADHINTS (-1012)
#define EAI_PROTOCOL (-1013)
