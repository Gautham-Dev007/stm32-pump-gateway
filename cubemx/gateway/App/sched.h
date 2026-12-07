#ifndef SCHED_H
#define SCHED_H

#include <stdint.h>

typedef struct {
    const char *name;
    uint32_t period_ms;
    void (*fn)(void);
    uint32_t last_ms;
    uint32_t runs;
    uint32_t max_us;
} sched_task_t;

void sched_init(sched_task_t *tasks, unsigned count);
void sched_run(void);  /* one pass over all tasks */
const sched_task_t *sched_tasks(unsigned *count);
uint32_t sched_max_loop_us(void);

#endif
