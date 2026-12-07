#include "sched.h"

#include "board.h"

static sched_task_t *list;
static unsigned n_tasks;
static uint32_t max_loop_us;

/* Microseconds from SysTick: ms tick plus the current SysTick count (counts down from LOAD). */
static uint32_t now_us(void)
{
    uint32_t ms, val;
    do {
        ms = HAL_GetTick();
        val = SysTick->VAL;
    } while (ms != HAL_GetTick());
    uint32_t load = SysTick->LOAD + 1u;
    return ms * 1000u + ((load - val) * 1000u) / load;
}

void sched_init(sched_task_t *tasks, unsigned count)
{
    list = tasks;
    n_tasks = count;
    uint32_t t = HAL_GetTick();
    for (unsigned i = 0; i < count; i++) {
        list[i].last_ms = t;
        list[i].runs = 0;
        list[i].max_us = 0;
    }
}

void sched_run(void)
{
    uint32_t loop_start = now_us();
    for (unsigned i = 0; i < n_tasks; i++) {
        sched_task_t *t = &list[i];
        uint32_t now = HAL_GetTick();
        if (t->period_ms != 0u && (now - t->last_ms) < t->period_ms) {
            continue;
        }
        /* Advance by whole periods so the average rate stays exact even if a run is late. */
        if (t->period_ms != 0u) {
            t->last_ms += t->period_ms * ((now - t->last_ms) / t->period_ms);
        }
        uint32_t s = now_us();
        t->fn();
        uint32_t d = now_us() - s;
        if (d > t->max_us) {
            t->max_us = d;
        }
        t->runs++;
    }
    uint32_t d = now_us() - loop_start;
    if (d > max_loop_us) {
        max_loop_us = d;
    }
}

const sched_task_t *sched_tasks(unsigned *count)
{
    *count = n_tasks;
    return list;
}

uint32_t sched_max_loop_us(void)
{
    return max_loop_us;
}
