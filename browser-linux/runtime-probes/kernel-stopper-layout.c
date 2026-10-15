/* Include the actual pinned private declarations, not a mirrored ABI.
 * Its function bodies may be emitted in this diagnostic object, but this
 * object is never linked into the kernel or executed. Only .sting_layout
 * is decoded; all artifacts remain outside the public runtime bundle. */
#include "/work-buildlinux/linux/kernel/stop_machine.c"
#include "kernel-layout-records.h"

const struct sting_layout_entry sting_kernel_stopper_layout[]
__attribute__((used, section(".sting_layout"))) = {
    VALUE("stopper_size", sizeof(struct cpu_stopper)),
    FIELD("stopper_thread", struct cpu_stopper, thread),
    FIELD("stopper_lock", struct cpu_stopper, lock),
    FIELD("stopper_enabled", struct cpu_stopper, enabled),
    FIELD("stopper_works", struct cpu_stopper, works),
    FIELD("stopper_stop_work", struct cpu_stopper, stop_work),
    FIELD("stopper_caller", struct cpu_stopper, caller),
    FIELD("stopper_fn", struct cpu_stopper, fn),
    VALUE("stopwork_size", sizeof(struct cpu_stop_work)),
    FIELD("stopwork_list", struct cpu_stop_work, list),
    FIELD("stopwork_fn", struct cpu_stop_work, fn),
    FIELD("stopwork_caller", struct cpu_stop_work, caller),
    FIELD("stopwork_arg", struct cpu_stop_work, arg),
    FIELD("stopwork_done", struct cpu_stop_work, done),
    VALUE("stopdone_size", sizeof(struct cpu_stop_done)),
    FIELD("stopdone_nr_todo", struct cpu_stop_done, nr_todo),
    FIELD("stopdone_ret", struct cpu_stop_done, ret),
    FIELD("stopdone_completion", struct cpu_stop_done, completion),
    VALUE("completion_size", sizeof(struct completion)),
    FIELD("completion_done", struct completion, done),
    FIELD("completion_wait", struct completion, wait),
    VALUE("swait_head_size", sizeof(struct swait_queue_head)),
    FIELD("swait_head_lock", struct swait_queue_head, lock),
    FIELD("swait_head_task_list", struct swait_queue_head, task_list),
    VALUE("list_head_size", sizeof(struct list_head)),
    FIELD("list_head_next", struct list_head, next),
    FIELD("list_head_prev", struct list_head, prev),
    VALUE("multistop_size", sizeof(struct multi_stop_data)),
    FIELD("multistop_fn", struct multi_stop_data, fn),
    FIELD("multistop_data", struct multi_stop_data, data),
    FIELD("multistop_num_threads", struct multi_stop_data, num_threads),
    FIELD("multistop_active_cpus", struct multi_stop_data, active_cpus),
    FIELD("multistop_state", struct multi_stop_data, state),
    FIELD("multistop_thread_ack", struct multi_stop_data, thread_ack),
    VALUE("multistop_none", MULTI_STOP_NONE),
    VALUE("multistop_prepare", MULTI_STOP_PREPARE),
    VALUE("multistop_disable_irq", MULTI_STOP_DISABLE_IRQ),
    VALUE("multistop_run", MULTI_STOP_RUN),
    VALUE("multistop_exit", MULTI_STOP_EXIT),
    FIELD("task_wake_q", struct task_struct, wake_q),
    FIELD("wake_q_next", struct wake_q_node, next),
    FIELD("swait_task", struct swait_queue, task),
    FIELD("swait_task_list", struct swait_queue, task_list),
};
