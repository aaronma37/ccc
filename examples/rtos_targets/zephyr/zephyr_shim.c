#include <zephyr/kernel.h>

#define CCC_MAX_ZEPHYR_THREADS 16

static const CccZephyrThreadReg* g_zthreads[CCC_MAX_ZEPHYR_THREADS];
static size_t g_zthread_count = 0;

void ccc_zephyr_register_thread(const CccZephyrThreadReg* reg) {
    if (reg && g_zthread_count < CCC_MAX_ZEPHYR_THREADS) {
        g_zthreads[g_zthread_count++] = reg;
    }
}

void k_msleep(int32_t ms) {
    (void)ms;
}

void k_thread_join_all(void) {
    for (size_t i = 0; i < g_zthread_count; ++i) {
        if (g_zthreads[i] && g_zthreads[i]->entry) {
            g_zthreads[i]->entry(g_zthreads[i]->p1, g_zthreads[i]->p2, g_zthreads[i]->p3);
        }
    }
}
