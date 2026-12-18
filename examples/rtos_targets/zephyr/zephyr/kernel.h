#pragma once

#include <stddef.h>
#include <stdint.h>

/* Minimal Zephyr K_THREAD_DEFINE API surface for host simulation & CI.
 * On real Zephyr targets (west build -b qemu_cortex_m3 / stm32f4_disco),
 * the Zephyr SDK provides <zephyr/kernel.h> natively.
 */
typedef void (*k_thread_entry_t)(void*, void*, void*);

typedef struct {
    const char* name;
    k_thread_entry_t entry;
    void* p1;
    void* p2;
    void* p3;
    int prio;
} CccZephyrThreadReg;

void ccc_zephyr_register_thread(const CccZephyrThreadReg* reg);
void k_msleep(int32_t ms);
void k_thread_join_all(void);

#define K_THREAD_DEFINE(name, stack_size, entry, p1, p2, p3, prio, options, delay) \
    static const CccZephyrThreadReg _dc_zreg_##name = {                             \
        #name, (entry), (p1), (p2), (p3), (prio)                                   \
    };                                                                             \
    __attribute__((constructor)) static void _dc_zinit_##name(void) {              \
        ccc_zephyr_register_thread(&_dc_zreg_##name);                               \
    }
