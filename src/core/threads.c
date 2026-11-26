#include "core/threads.h"
#include "core/log.h"

#include <pthread.h>
#include <stdatomic.h>

typedef struct
{
    pthread_t threads[MAX_WORKER_THREADS];
    int count;

    pthread_mutex_t mutex;
    pthread_cond_t start_cond;
    pthread_cond_t done_cond;

    atomic_size_t next_tile;
    size_t total_tiles;
    int workers_pending;

    int tiles_x;
    int tiles_y;
    int tile_size;
    int screen_w;
    int screen_h;

    TileFunc func;
    void *userdata;

    bool frame_gen;
    bool shutdown;

    int tile_owners[1024];
} ThreadPool;

static ThreadPool g_pool = {0};

static __thread int t_worker_id = -1;

static void *worker_func(void *arg)
{
    t_worker_id = (int)(long)arg;
    bool last_gen = false;

    pthread_mutex_lock(&g_pool.mutex);
    while (1)
    {
        while (g_pool.frame_gen == last_gen && !g_pool.shutdown)
            pthread_cond_wait(&g_pool.start_cond, &g_pool.mutex);

        if (g_pool.shutdown)
            break;

        last_gen = g_pool.frame_gen;
        pthread_mutex_unlock(&g_pool.mutex);

        while (1)
        {
            size_t tile = atomic_fetch_add_explicit(&g_pool.next_tile, 1, memory_order_relaxed);
            if (tile >= g_pool.total_tiles)
                break;

            if (tile < 1024)
                g_pool.tile_owners[tile] = t_worker_id;

            int tx = tile % g_pool.tiles_x;
            int ty = tile / g_pool.tiles_x;
            int px = tx * g_pool.tile_size;
            int py = ty * g_pool.tile_size;
            int pw = g_pool.tile_size;
            int ph = g_pool.tile_size;

            if (pw > g_pool.screen_w - px)
                pw = g_pool.screen_w - px;
            if (ph > g_pool.screen_h - py)
                ph = g_pool.screen_h - py;

            g_pool.func(px, py, pw, ph, g_pool.userdata);
        }

        pthread_mutex_lock(&g_pool.mutex);
        if (--g_pool.workers_pending == 0)
            pthread_cond_signal(&g_pool.done_cond);
    }

    pthread_mutex_unlock(&g_pool.mutex);
    return NULL;
}

void threadpool_init(int num_threads)
{
    if (g_pool.count != 0)
        return;
    if (num_threads < 1)
        num_threads = 1;
    if (num_threads > MAX_WORKER_THREADS)
        num_threads = MAX_WORKER_THREADS;

    int error = pthread_mutex_init(&g_pool.mutex, NULL);
    if (error != 0)
    {
        LOG_WARN("Thread pool mutex initialization failed (%d)", error);
        return;
    }
    error = pthread_cond_init(&g_pool.start_cond, NULL);
    if (error != 0)
    {
        LOG_WARN("Thread pool start condition initialization failed (%d)", error);
        pthread_mutex_destroy(&g_pool.mutex);
        return;
    }
    error = pthread_cond_init(&g_pool.done_cond, NULL);
    if (error != 0)
    {
        LOG_WARN("Thread pool completion condition initialization failed (%d)", error);
        pthread_cond_destroy(&g_pool.start_cond);
        pthread_mutex_destroy(&g_pool.mutex);
        return;
    }

    g_pool.frame_gen = false;
    g_pool.shutdown = false;

    for (int i = 0; i < num_threads; i++)
    {
        error = pthread_create(&g_pool.threads[i], NULL, worker_func, (void *)(long)i);
        if (error != 0)
        {
            LOG_WARN("Thread pool worker creation failed (%d)", error);
            break;
        }
        g_pool.count++;
    }

    if (g_pool.count == 0)
    {
        pthread_cond_destroy(&g_pool.done_cond);
        pthread_cond_destroy(&g_pool.start_cond);
        pthread_mutex_destroy(&g_pool.mutex);
        return;
    }
    LOG_INFO("Thread pool initialized: %d workers", g_pool.count);
}

void threadpool_shutdown(void)
{
    if (g_pool.count == 0)
        return;

    pthread_mutex_lock(&g_pool.mutex);
    g_pool.shutdown = true;
    pthread_cond_broadcast(&g_pool.start_cond);
    pthread_mutex_unlock(&g_pool.mutex);

    for (int i = 0; i < g_pool.count; i++)
        pthread_join(g_pool.threads[i], NULL);

    pthread_mutex_destroy(&g_pool.mutex);
    pthread_cond_destroy(&g_pool.start_cond);
    pthread_cond_destroy(&g_pool.done_cond);

    int old_count = g_pool.count;
    g_pool.count = 0;
    g_pool.tiles_x = 0;
    g_pool.tiles_y = 0;
    LOG_INFO("Thread pool shut down (%d workers)", old_count);
}

void threadpool_dispatch(int tiles_x, int tiles_y, int tile_size,
                         int screen_w, int screen_h,
                         TileFunc func, void *userdata)
{
    // Dispatch and pool lifecycle are owned by the render thread.
    if (g_pool.count == 0)
        return;

    pthread_mutex_lock(&g_pool.mutex);
    g_pool.tiles_x = tiles_x;
    g_pool.tiles_y = tiles_y;
    g_pool.tile_size = tile_size;
    g_pool.screen_w = screen_w;
    g_pool.screen_h = screen_h;
    g_pool.func = func;
    g_pool.userdata = userdata;
    g_pool.total_tiles = (size_t)tiles_x * tiles_y;

    atomic_store_explicit(&g_pool.next_tile, 0, memory_order_relaxed);
    g_pool.workers_pending = g_pool.count;

    g_pool.frame_gen = !g_pool.frame_gen;
    pthread_cond_broadcast(&g_pool.start_cond);

    while (g_pool.workers_pending != 0)
        pthread_cond_wait(&g_pool.done_cond, &g_pool.mutex);
    pthread_mutex_unlock(&g_pool.mutex);
}

int threadpool_get_count(void)
{
    return g_pool.count;
}

bool threadpool_is_active(void)
{
    return g_pool.count > 0;
}

const int *threadpool_get_tile_owners(void)
{
    return g_pool.tile_owners;
}

int threadpool_get_tiles_x(void)
{
    return g_pool.tiles_x;
}

int threadpool_get_tiles_y(void)
{
    return g_pool.tiles_y;
}
