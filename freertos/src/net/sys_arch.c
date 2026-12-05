#include "lwip/opt.h"
#include "lwip/sys.h"
#include "lwip/err.h"
#include "p1_board.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

uint32_t lwip_p1_rand32(void) {
    uint32_t v = 0;
    if (p1_rng_read32(&v)) {
        return v;
    }
    return (uint32_t)xTaskGetTickCount() ^ 0xA5A55A5Au;
}

void sys_init(void) {
    /* Nothing required for FreeRTOS */
}

u32_t sys_now(void) {
    return (u32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

u32_t sys_jiffies(void) {
    return (u32_t)xTaskGetTickCount();
}

sys_prot_t sys_arch_protect(void) {
    taskENTER_CRITICAL();
    return 0;
}

void sys_arch_unprotect(sys_prot_t pval) {
    (void)pval;
    taskEXIT_CRITICAL();
}

/* ============================================================================
 * Semaphores
 * ============================================================================ */

err_t sys_sem_new(sys_sem_t* sem, u8_t count) {
    *sem = xSemaphoreCreateBinary();
    if (*sem == NULL) {
        return ERR_MEM;
    }
    if (count > 0u) {
        xSemaphoreGive(*sem);
    }
    return ERR_OK;
}

void sys_sem_free(sys_sem_t* sem) {
    if (sem != NULL && *sem != NULL) {
        vSemaphoreDelete(*sem);
        *sem = NULL;
    }
}

void sys_sem_signal(sys_sem_t* sem) {
    xSemaphoreGive(*sem);
}

u32_t sys_arch_sem_wait(sys_sem_t* sem, u32_t timeout) {
    const TickType_t start = xTaskGetTickCount();
    const TickType_t ticks = (timeout == 0u) ? portMAX_DELAY : pdMS_TO_TICKS(timeout);
    if (xSemaphoreTake(*sem, ticks) == pdTRUE) {
        return (u32_t)((xTaskGetTickCount() - start) * portTICK_PERIOD_MS);
    }
    return SYS_ARCH_TIMEOUT;
}

/* ============================================================================
 * Mutexes
 * ============================================================================ */

err_t sys_mutex_new(sys_mutex_t* mutex) {
    *mutex = xSemaphoreCreateMutex();
    return (*mutex != NULL) ? ERR_OK : ERR_MEM;
}

void sys_mutex_free(sys_mutex_t* mutex) {
    if (mutex != NULL && *mutex != NULL) {
        vSemaphoreDelete(*mutex);
        *mutex = NULL;
    }
}

void sys_mutex_lock(sys_mutex_t* mutex) {
    xSemaphoreTake(*mutex, portMAX_DELAY);
}

void sys_mutex_unlock(sys_mutex_t* mutex) {
    xSemaphoreGive(*mutex);
}

/* ============================================================================
 * Mailboxes (FreeRTOS queues of void*)
 * ============================================================================ */

err_t sys_mbox_new(sys_mbox_t* mbox, int size) {
    *mbox = xQueueCreate((UBaseType_t)(size > 0 ? size : 1), sizeof(void*));
    return (*mbox != NULL) ? ERR_OK : ERR_MEM;
}

void sys_mbox_free(sys_mbox_t* mbox) {
    if (mbox != NULL && *mbox != NULL) {
        vQueueDelete(*mbox);
        *mbox = NULL;
    }
}

void sys_mbox_post(sys_mbox_t* mbox, void* msg) {
    xQueueSendToBack(*mbox, &msg, portMAX_DELAY);
}

err_t sys_mbox_trypost(sys_mbox_t* mbox, void* msg) {
    return (xQueueSendToBack(*mbox, &msg, 0) == pdTRUE) ? ERR_OK : ERR_MEM;
}

err_t sys_mbox_trypost_fromisr(sys_mbox_t* mbox, void* msg) {
    BaseType_t woken = pdFALSE;
    if (xQueueSendToBackFromISR(*mbox, &msg, &woken) == pdTRUE) {
        portYIELD_FROM_ISR(woken);
        return ERR_OK;
    }
    return ERR_MEM;
}

u32_t sys_arch_mbox_fetch(sys_mbox_t* mbox, void** msg, u32_t timeout) {
    void* dummy = NULL;
    void** dst = (msg != NULL) ? msg : &dummy;
    const TickType_t start = xTaskGetTickCount();
    const TickType_t ticks = (timeout == 0u) ? portMAX_DELAY : pdMS_TO_TICKS(timeout);
    if (xQueueReceive(*mbox, dst, ticks) == pdTRUE) {
        return (u32_t)((xTaskGetTickCount() - start) * portTICK_PERIOD_MS);
    }
    *dst = NULL;
    return SYS_ARCH_TIMEOUT;
}

u32_t sys_arch_mbox_tryfetch(sys_mbox_t* mbox, void** msg) {
    void* dummy = NULL;
    void** dst = (msg != NULL) ? msg : &dummy;
    if (xQueueReceive(*mbox, dst, 0) == pdTRUE) {
        return 0u;
    }
    *dst = NULL;
    return SYS_MBOX_EMPTY;
}

/* ============================================================================
 * Threads
 * ============================================================================ */

sys_thread_t sys_thread_new(const char* name, lwip_thread_fn thread, void* arg, int stacksize, int prio) {
    TaskHandle_t handle = NULL;
    if (xTaskCreate(thread, name, (configSTACK_DEPTH_TYPE)stacksize, arg, (UBaseType_t)prio, &handle) != pdPASS) {
        return NULL;
    }
    return handle;
}
