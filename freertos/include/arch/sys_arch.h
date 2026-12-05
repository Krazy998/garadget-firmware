#pragma once

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

typedef SemaphoreHandle_t sys_sem_t;
typedef SemaphoreHandle_t sys_mutex_t;
typedef QueueHandle_t     sys_mbox_t;
typedef TaskHandle_t      sys_thread_t;
typedef UBaseType_t       sys_prot_t;

#define SYS_MBOX_NULL               ((sys_mbox_t)NULL)
#define SYS_SEM_NULL                ((sys_sem_t)NULL)
#define SYS_MUTEX_NULL              ((sys_mutex_t)NULL)

#define sys_sem_valid(sem)          ((sem) != NULL && *(sem) != NULL)
#define sys_sem_set_invalid(sem)    do { if ((sem) != NULL) { *(sem) = NULL; } } while (0)

#define sys_mutex_valid(mut)        ((mut) != NULL && *(mut) != NULL)
#define sys_mutex_set_invalid(mut)  do { if ((mut) != NULL) { *(mut) = NULL; } } while (0)

#define sys_mbox_valid(mbox)        ((mbox) != NULL && *(mbox) != NULL)
#define sys_mbox_set_invalid(mbox)  do { if ((mbox) != NULL) { *(mbox) = NULL; } } while (0)
