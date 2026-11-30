#pragma once

/* ZMK's low-priority work queue. The driver only ever aims its frames at this
 * queue, so the test needs nothing more than the declaration. */
struct k_work_q;

struct k_work_q *zmk_workqueue_lowprio_work_q(void);
