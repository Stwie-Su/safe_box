#include "platform/thread_util.h"

#include "core/support/worker.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct job {
    worker_fn_t fn;
    worker_done_t done;
    void *arg;
    struct job *next;
} job_t;

static pthread_t g_thread;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static job_t *g_pending_head, *g_pending_tail;
static job_t *g_done_head, *g_done_tail;
static bool g_started;
static bool g_stopping;

static void *worker_main(void *arg)
{
    (void)arg;
    safe_thread_setname("safe-worker");
    for (;;) {
        pthread_mutex_lock(&g_lock);
        while (!g_pending_head && !g_stopping)
            pthread_cond_wait(&g_cond, &g_lock);

        if (!g_pending_head) {
            pthread_mutex_unlock(&g_lock);
            break;
        }

        job_t *job = g_pending_head;
        g_pending_head = job->next;
        if (!g_pending_head) g_pending_tail = NULL;
        pthread_mutex_unlock(&g_lock);

        job->fn(job->arg);

        pthread_mutex_lock(&g_lock);
        job->next = NULL;
        if (g_done_tail) g_done_tail->next = job;
        else g_done_head = job;
        g_done_tail = job;
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

bool worker_init(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_started)
        g_started = pthread_create(&g_thread, NULL, worker_main, NULL) == 0;
    bool ready = g_started && !g_stopping;
    pthread_mutex_unlock(&g_lock);
    return ready;
}

bool worker_try_post(worker_fn_t fn, void *arg, worker_done_t done)
{
    if (!fn) return false;
    job_t *job = malloc(sizeof(*job));
    if (!job) return false;

    *job = (job_t){ .fn = fn, .done = done, .arg = arg };
    pthread_mutex_lock(&g_lock);
    if (!g_started || g_stopping) {
        pthread_mutex_unlock(&g_lock);
        free(job);
        return false;
    }

    if (g_pending_tail) g_pending_tail->next = job;
    else g_pending_head = job;
    g_pending_tail = job;
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);
    return true;
}

void worker_post(worker_fn_t fn, void *arg, worker_done_t done)
{
    if (!worker_try_post(fn, arg, done)) {
        free(arg);
        fputs("[worker] task submission failed\n", stderr);
    }
}

void worker_poll(void)
{
    /* 在锁外执行回调，允许回调提交新任务。 */
    pthread_mutex_lock(&g_lock);
    job_t *job = g_done_head;
    g_done_head = NULL;
    g_done_tail = NULL;
    pthread_mutex_unlock(&g_lock);

    while (job) {
        job_t *next = job->next;
        if (job->done) job->done(job->arg);
        else free(job->arg);
        free(job);
        job = next;
    }
}

void worker_shutdown(void)
{
    pthread_mutex_lock(&g_lock);
    if (!g_started || g_stopping) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_stopping = true;
    pthread_cond_signal(&g_cond);
    pthread_mutex_unlock(&g_lock);

    pthread_join(g_thread, NULL);
    worker_poll();

    pthread_mutex_lock(&g_lock);
    g_started = false;
    g_stopping = false;
    pthread_mutex_unlock(&g_lock);
}
