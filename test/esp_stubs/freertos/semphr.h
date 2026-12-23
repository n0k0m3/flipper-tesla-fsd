#pragma once
// The host test has one thread: a mutex has nothing to do.
typedef int *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    static int mutex;
    return &mutex;
}
static inline void xSemaphoreTake(SemaphoreHandle_t, unsigned) {}
static inline void xSemaphoreGive(SemaphoreHandle_t) {}
