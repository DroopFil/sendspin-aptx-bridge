/* Host shim: one task whose priority the tests can read. */
#pragma once
typedef unsigned UBaseType_t;
typedef void *TaskHandle_t;
#define configMAX_PRIORITIES 25
extern UBaseType_t stub_task_prio;      /* priority of the one task */
extern UBaseType_t stub_lock_prio_min;  /* lowest priority seen at a lock take */
static inline UBaseType_t uxTaskPriorityGet(TaskHandle_t t)
{
    (void)t;
    return stub_task_prio;
}
static inline void vTaskPrioritySet(TaskHandle_t t, UBaseType_t p)
{
    (void)t;
    stub_task_prio = p;
}
