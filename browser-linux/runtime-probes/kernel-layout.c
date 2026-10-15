#include <linux/stddef.h>
#include <linux/sched.h>
#include <asm/current.h>
#include <asm/page_types.h>
#include <asm/switch_to.h>

/* Data only: compiled against the matched kernel's generated configuration.
 * This object is never linked into or executed by the guest kernel. */
#include "kernel-layout-records.h"

const struct sting_layout_entry sting_kernel_layout[]
__attribute__((used, section(".sting_layout"))) = {
    VALUE("schema", 1),
    VALUE("entry_size", sizeof(struct sting_layout_entry)),
    VALUE("pointer_size", sizeof(void *)),
    VALUE("task_struct_size", sizeof(struct task_struct)),
    VALUE("thread_size", THREAD_SIZE),
    FIELD("task_tasks", struct task_struct, tasks),
    FIELD("task_comm", struct task_struct, comm),
    VALUE("task_comm_size", sizeof(((struct task_struct *)0)->comm)),
    FIELD("task_pid", struct task_struct, pid),
    FIELD("task_tgid", struct task_struct, tgid),
    FIELD("task_state", struct task_struct, __state),
    FIELD("task_exit_state", struct task_struct, exit_state),
    FIELD("task_flags", struct task_struct, flags),
    FIELD("task_stack", struct task_struct, stack),
    FIELD("task_thread_sp", struct task_struct, thread.sp),
    FIELD("task_on_rq", struct task_struct, on_rq),
#ifdef CONFIG_SMP
    FIELD("task_on_cpu", struct task_struct, on_cpu),
#endif
    FIELD("pcpu_current_task", struct pcpu_hot, current_task),
    FIELD("pcpu_cpu_number", struct pcpu_hot, cpu_number),
    FIELD("pcpu_preempt_count", struct pcpu_hot, preempt_count),
    FIELD("pcpu_top_of_stack", struct pcpu_hot, top_of_stack),
    VALUE("pcpu_hot_size", sizeof(struct pcpu_hot)),
    FIELD("inactive_frame_bp", struct inactive_task_frame, bp),
    FIELD("inactive_frame_ret", struct inactive_task_frame, ret_addr),
    VALUE("inactive_frame_size", sizeof(struct inactive_task_frame)),
    VALUE("TASK_RUNNING", TASK_RUNNING),
    VALUE("TASK_INTERRUPTIBLE", TASK_INTERRUPTIBLE),
    VALUE("TASK_UNINTERRUPTIBLE", TASK_UNINTERRUPTIBLE),
    VALUE("TASK_PARKED", TASK_PARKED),
    VALUE("TASK_DEAD", TASK_DEAD),
    VALUE("TASK_IDLE", TASK_IDLE),
    VALUE("PF_KTHREAD", PF_KTHREAD),
};
