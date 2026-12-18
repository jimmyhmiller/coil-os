// SPDX-License-Identifier: GPL-2.0-only
/*
 * Linux threads, sleeping, locks, timers and deferred work on one processor.
 *
 * Each Linux thread has its own stack and runs until it sleeps. Coil OS's
 * stack is the scheduler: threads_run() polls the card, runs softirq work and
 * gives every thread that can run a turn. Nothing is preempted, so a lock only
 * has to hold across a sleep.
 */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/debug.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include "host.h"

#define STACK_BYTES (32 * 1024)
#define STACK_MARK 0x6c696f43206b6361UL
#define WAIT_FOREVER U64_MAX
#define MAX_WORKERS 8
#define TURN_US 2000

struct thread {
	struct list_head node;
	void *stack_pointer;
	unsigned long *stack;
	int (*run)(void *);
	void *data;
	u64 wake_at;
	struct mutex *wants;
	int result;
	bool should_stop, should_park, parked, finished, kept;
	struct task_struct task; /* must be last: it ends with processor state */
};

struct workqueue_struct {
	struct list_head work;
	struct list_head workers;
	int worker_count, limit;
	char name[24];
};

struct worker {
	struct list_head node;
	struct workqueue_struct *queue;
	struct work_struct *current_work;
	struct thread *thread;
	bool idle;
};

DEFINE_PER_CPU_ALIGNED(struct pcpu_hot, pcpu_hot);
unsigned long linux_irqs_disabled;
unsigned long volatile __cacheline_aligned_in_smp jiffies;
struct workqueue_struct *system_wq, *system_unbound_wq, *system_freezable_wq;
struct workqueue_struct *system_power_efficient_wq;

static struct thread *coil; /* stands for Coil OS's own stack */
static LIST_HEAD(threads);
static HLIST_HEAD(timers);
static struct tasklet_struct *tasklets;
static struct rcu_head *callbacks, **callbacks_end = &callbacks;
static u64 started, turn_ends;

u64 now_us(void)
{
	return host.microseconds();
}

static u64 update_time(void)
{
	u64 now = now_us();

	jiffies = INITIAL_JIFFIES + div_u64((now - started) * HZ, USEC_PER_SEC);
	return now;
}

static struct thread *thread_of(struct task_struct *task)
{
	return container_of(task, struct thread, task);
}

static struct thread *this_thread(void)
{
	return thread_of(current);
}

bool in_thread(void)
{
	return this_thread() != coil;
}

/* void switch_stack(void **save, void *load) */
asm(".pushsection .text\n"
    "switch_stack:\n"
    "	pushq %rbp\n	pushq %rbx\n	pushq %r12\n"
    "	pushq %r13\n	pushq %r14\n	pushq %r15\n"
    "	movq %rsp, (%rdi)\n"
    "	movq %rsi, %rsp\n"
    "	popq %r15\n	popq %r14\n	popq %r13\n"
    "	popq %r12\n	popq %rbx\n	popq %rbp\n"
    "	retq\n"
    ".popsection\n");
void switch_stack(void **save, void *load);

static void __noreturn thread_main(void)
{
	struct thread *thread = this_thread();

	thread->result = thread->run(thread->data);
	thread->finished = true;
	WRITE_ONCE(thread->task.__state, TASK_DEAD);
	switch_stack(&thread->stack_pointer, coil->stack_pointer);
	linux_stop("A finished Linux thread ran again");
}

static void check_can_sleep(void)
{
	if (!in_thread())
		linux_stop("Linux code slept outside a thread, from %px",
			   __builtin_return_address(0));
	if (pcpu_hot.preempt_count)
		linux_stop("Linux thread %s slept with softirqs off",
			   current->comm);
}

/* Sleep until woken or until the given time. Threads marked running yield. */
static void sleep_until(u64 when)
{
	struct thread *thread = this_thread();

	check_can_sleep();
	thread->wake_at = when;
	switch_stack(&thread->stack_pointer, coil->stack_pointer);
	thread->wake_at = WAIT_FOREVER;
}

static bool can_run(struct thread *thread, u64 now)
{
	if (thread->finished)
		return false;
	if (thread->wants)
		return !mutex_is_locked(thread->wants);
	if (READ_ONCE(thread->task.__state) == TASK_RUNNING)
		return true;
	if (thread->wake_at <= now) {
		WRITE_ONCE(thread->task.__state, TASK_RUNNING);
		return true;
	}
	return false;
}

static void free_thread(struct thread *thread)
{
	list_del(&thread->node);
	kfree(thread->stack);
	kfree(thread);
}

static void run_thread(struct thread *thread)
{
	turn_ends = now_us() + TURN_US;
	pcpu_hot.current_task = &thread->task;
	switch_stack(&coil->stack_pointer, thread->stack_pointer);
	pcpu_hot.current_task = &coil->task;
	if (thread->stack[0] != STACK_MARK)
		linux_stop("Linux thread %s overflowed its stack", thread->task.comm);
}

struct task_struct *kthread_create_on_node(int (*run)(void *), void *data, int node,
					   const char *name, ...)
{
	struct thread *thread = kzalloc(sizeof(*thread), GFP_KERNEL);
	unsigned long *top;
	va_list arguments;

	if (!thread)
		return ERR_PTR(-ENOMEM);
	thread->stack = kmalloc(STACK_BYTES, GFP_KERNEL);
	if (!thread->stack) {
		kfree(thread);
		return ERR_PTR(-ENOMEM);
	}
	thread->stack[0] = STACK_MARK;
	top = thread->stack + STACK_BYTES / sizeof(*top);
	*--top = 0; /* keep the entry stack alignment of a called function */
	*--top = (unsigned long)thread_main;
	for (int i = 0; i < 6; i++)
		*--top = 0;
	thread->stack_pointer = top;
	thread->run = run;
	thread->data = data;
	thread->wake_at = WAIT_FOREVER;
	thread->kept = true;
	va_start(arguments, name);
	vsnprintf(thread->task.comm, sizeof(thread->task.comm), name, arguments);
	va_end(arguments);
	WRITE_ONCE(thread->task.__state, TASK_UNINTERRUPTIBLE);
	list_add_tail(&thread->node, &threads);
	return &thread->task;
}

int wake_up_process(struct task_struct *task)
{
	if (READ_ONCE(task->__state) == TASK_RUNNING || thread_of(task)->finished)
		return 0;
	WRITE_ONCE(task->__state, TASK_RUNNING);
	return 1;
}

void schedule(void)
{
	sleep_until(WAIT_FOREVER);
}

long schedule_timeout(long timeout)
{
	unsigned long end = jiffies + timeout;

	if (timeout == MAX_SCHEDULE_TIMEOUT) {
		schedule();
		return timeout;
	}
	if (timeout < 0)
		linux_stop("schedule_timeout with negative time %ld", timeout);
	/* One extra tick, because the current one has partly passed. */
	sleep_until(now_us() + jiffies_to_usecs(timeout + 1));
	timeout = end - jiffies;
	return timeout < 0 ? 0 : timeout;
}

int __cond_resched(void)
{
	if (!in_thread() || pcpu_hot.preempt_count || now_us() < turn_ends)
		return 0;
	sleep_until(0);
	return 1;
}

static void sleep_us(u64 microseconds)
{
	u64 end = now_us() + microseconds;

	do {
		set_current_state(TASK_UNINTERRUPTIBLE);
		sleep_until(end);
	} while (now_us() < end);
	__set_current_state(TASK_RUNNING);
}

void msleep(unsigned int milliseconds)
{
	sleep_us((u64)milliseconds * USEC_PER_MSEC);
}

void usleep_range_state(unsigned long low, unsigned long high, unsigned int state)
{
	sleep_us(low);
}

void __const_udelay(unsigned long scaled)
{
	/* udelay() multiplies by 2^32 / 10^6, rounded. */
	u64 end = now_us() + DIV_ROUND_UP(scaled, 0x10c7UL) + 1;

	while (now_us() < end)
		cpu_relax();
}

bool kthread_should_stop(void)
{
	return this_thread()->should_stop;
}

bool kthread_should_park(void)
{
	return this_thread()->should_park;
}

void kthread_parkme(void)
{
	struct thread *thread = this_thread();

	while (thread->should_park) {
		thread->parked = true;
		set_current_state(TASK_PARKED);
		schedule();
	}
	thread->parked = false;
	__set_current_state(TASK_RUNNING);
}

int kthread_park(struct task_struct *task)
{
	struct thread *thread = thread_of(task);

	if (thread->finished)
		return -ENOSYS;
	thread->should_park = true;
	wake_up_process(task);
	while (!thread->parked && !thread->finished)
		sleep_us(50);
	return 0;
}

void kthread_unpark(struct task_struct *task)
{
	thread_of(task)->should_park = false;
	wake_up_process(task);
}

int kthread_stop(struct task_struct *task)
{
	struct thread *thread = thread_of(task);
	int result;

	thread->should_stop = true;
	kthread_unpark(task);
	while (!thread->finished)
		sleep_us(50);
	result = thread->result;
	thread->kept = false; /* threads_run() frees it */
	return result;
}

void sched_set_fifo_low(struct task_struct *task)
{
	/* All threads take turns. */
}

/* Waiting */

void __init_waitqueue_head(struct wait_queue_head *queue, const char *name,
			   struct lock_class_key *key)
{
	spin_lock_init(&queue->lock);
	INIT_LIST_HEAD(&queue->head);
}

void __init_swait_queue_head(struct swait_queue_head *queue, const char *name,
			     struct lock_class_key *key)
{
	raw_spin_lock_init(&queue->lock);
	INIT_LIST_HEAD(&queue->task_list);
}

static int wake_waiter(struct wait_queue_entry *entry, unsigned int mode, int flags,
		       void *key)
{
	struct task_struct *task = entry->private;

	if (!(READ_ONCE(task->__state) & mode))
		return 0;
	wake_up_process(task);
	list_del_init(&entry->entry);
	return 1;
}

void init_wait_entry(struct wait_queue_entry *entry, int flags)
{
	entry->flags = flags;
	entry->private = current;
	entry->func = wake_waiter;
	INIT_LIST_HEAD(&entry->entry);
}

long prepare_to_wait_event(struct wait_queue_head *queue, struct wait_queue_entry *entry,
			   int state)
{
	if (list_empty(&entry->entry)) {
		if (entry->flags & WQ_FLAG_EXCLUSIVE)
			__add_wait_queue_entry_tail(queue, entry);
		else
			__add_wait_queue(queue, entry);
	}
	set_current_state(state);
	return 0;
}

void finish_wait(struct wait_queue_head *queue, struct wait_queue_entry *entry)
{
	__set_current_state(TASK_RUNNING);
	list_del_init(&entry->entry);
}

int __wake_up(struct wait_queue_head *queue, unsigned int mode, int exclusive, void *key)
{
	struct wait_queue_entry *entry, *next;
	int woken = 0;

	list_for_each_entry_safe(entry, next, &queue->head, entry) {
		unsigned int flags = entry->flags;
		int result = entry->func(entry, mode, 0, key);

		if (result < 0)
			break;
		woken += result > 0;
		if (result && (flags & WQ_FLAG_EXCLUSIVE) && !--exclusive)
			break;
	}
	return woken;
}

void complete(struct completion *done)
{
	if (done->done != UINT_MAX)
		done->done++;
}

unsigned long wait_for_completion_timeout(struct completion *done, unsigned long timeout)
{
	unsigned long end = jiffies + timeout;

	while (!done->done) {
		if (time_after(jiffies, end))
			return 0;
		sleep_us(50);
	}
	if (done->done != UINT_MAX)
		done->done--;
	return max(1L, (long)(end - jiffies));
}

/* Mutexes. The owner field holds the owning task. */

void __mutex_init(struct mutex *lock, const char *name, struct lock_class_key *key)
{
	atomic_long_set(&lock->owner, 0);
	raw_spin_lock_init(&lock->wait_lock);
	INIT_LIST_HEAD(&lock->wait_list);
}

bool mutex_is_locked(struct mutex *lock)
{
	return atomic_long_read(&lock->owner) != 0;
}

int mutex_trylock(struct mutex *lock)
{
	if (mutex_is_locked(lock))
		return 0;
	atomic_long_set(&lock->owner, (long)current);
	return 1;
}

void mutex_lock(struct mutex *lock)
{
	if (atomic_long_read(&lock->owner) == (long)current)
		linux_stop("%s locked a mutex it already holds, from %px",
			   current->comm, __builtin_return_address(0));
	while (!mutex_trylock(lock)) {
		this_thread()->wants = lock;
		sleep_until(WAIT_FOREVER);
		this_thread()->wants = NULL;
	}
}

void mutex_unlock(struct mutex *lock)
{
	if (atomic_long_read(&lock->owner) != (long)current)
		linux_stop("%s unlocked a mutex it does not hold, from %px",
			   current->comm, __builtin_return_address(0));
	atomic_long_set(&lock->owner, 0);
}

/* Softirqs run from threads_run(), never inside a thread. */

void __local_bh_enable_ip(unsigned long address, unsigned int count)
{
	pcpu_hot.preempt_count -= count;
}

/* RCU. Reading code never sleeps, so between turns there are no readers. */

void call_rcu(struct rcu_head *head, rcu_callback_t function)
{
	head->next = NULL;
	head->func = function;
	*callbacks_end = head;
	callbacks_end = &head->next;
}

static bool run_callbacks(void)
{
	struct rcu_head *head = callbacks;

	callbacks = NULL;
	callbacks_end = &callbacks;
	for (struct rcu_head *next; head; head = next) {
		unsigned long offset = (unsigned long)head->func;

		next = head->next;
		if (__is_kvfree_rcu_offset(offset))
			kvfree((void *)head - offset);
		else
			head->func(head);
	}
	return callbacks != NULL;
}

void synchronize_rcu(void)
{
	check_can_sleep();
}

void synchronize_net(void)
{
	check_can_sleep();
}

void rcu_barrier(void)
{
	while (callbacks)
		sleep_us(50);
}

/* Timers */

void init_timer_key(struct timer_list *timer, void (*function)(struct timer_list *),
		    unsigned int flags, const char *name, struct lock_class_key *key)
{
	timer->entry.pprev = NULL;
	timer->function = function;
	timer->flags = flags;
}

int timer_delete(struct timer_list *timer)
{
	if (!timer_pending(timer))
		return 0;
	hlist_del_init(&timer->entry);
	return 1;
}

int timer_delete_sync(struct timer_list *timer)
{
	return timer_delete(timer);
}

int mod_timer(struct timer_list *timer, unsigned long expires)
{
	int pending = timer_delete(timer);
	struct timer_list *other, *last = NULL;

	timer->expires = expires;
	hlist_for_each_entry(other, &timers, entry) {
		if (time_after(other->expires, expires))
			break;
		last = other;
	}
	if (last)
		hlist_add_behind(&timer->entry, &last->entry);
	else
		hlist_add_head(&timer->entry, &timers);
	return pending;
}

void add_timer(struct timer_list *timer)
{
	mod_timer(timer, timer->expires);
}

static bool run_timers(void)
{
	bool ran = false;

	while (!hlist_empty(&timers)) {
		struct timer_list *timer = hlist_entry(timers.first, struct timer_list, entry);

		if (time_before(jiffies, timer->expires))
			break;
		timer_delete(timer);
		timer->function(timer);
		ran = true;
	}
	return ran;
}

static unsigned long round_up_second(unsigned long when)
{
	unsigned long rounded = roundup(when, HZ);

	return time_is_after_jiffies(rounded) ? rounded : when;
}

unsigned long round_jiffies(unsigned long when)
{
	return round_up_second(when);
}

unsigned long round_jiffies_up(unsigned long when)
{
	return round_up_second(when);
}

unsigned long round_jiffies_relative(unsigned long delta)
{
	return round_up_second(delta + jiffies) - jiffies;
}

unsigned int jiffies_to_msecs(const unsigned long ticks)
{
	return ticks * (MSEC_PER_SEC / HZ);
}

unsigned int jiffies_to_usecs(const unsigned long ticks)
{
	return ticks * (USEC_PER_SEC / HZ);
}

unsigned long __msecs_to_jiffies(const unsigned int milliseconds)
{
	if ((int)milliseconds < 0)
		return MAX_JIFFY_OFFSET;
	return DIV_ROUND_UP((unsigned long)milliseconds * HZ, MSEC_PER_SEC);
}

unsigned long __usecs_to_jiffies(const unsigned int microseconds)
{
	return DIV_ROUND_UP((unsigned long)microseconds * HZ, USEC_PER_SEC);
}

ktime_t ktime_get(void)
{
	return (now_us() - started) * NSEC_PER_USEC;
}

ktime_t ktime_get_with_offset(enum tk_offsets offset)
{
	if (offset != TK_OFFS_BOOT)
		linux_stop("Coil OS has no wall clock for Linux (offset %d)", offset);
	return ktime_get();
}

time64_t ktime_get_seconds(void)
{
	return div_u64(now_us() - started, USEC_PER_SEC);
}

/* Tasklets */

void tasklet_init(struct tasklet_struct *tasklet, void (*function)(unsigned long),
		  unsigned long data)
{
	*tasklet = (struct tasklet_struct){ .func = function, .data = data };
}

void tasklet_setup(struct tasklet_struct *tasklet,
		   void (*callback)(struct tasklet_struct *))
{
	*tasklet = (struct tasklet_struct){ .callback = callback, .use_callback = true };
}

void __tasklet_schedule(struct tasklet_struct *tasklet)
{
	struct tasklet_struct **end = &tasklets;

	while (*end)
		end = &(*end)->next;
	tasklet->next = NULL;
	*end = tasklet;
}

void tasklet_kill(struct tasklet_struct *tasklet)
{
	while (test_bit(TASKLET_STATE_SCHED, &tasklet->state))
		sleep_us(50);
}

static void run_tasklets(void)
{
	struct tasklet_struct *list = tasklets;

	tasklets = NULL;
	for (struct tasklet_struct *next; list; list = next) {
		next = list->next;
		if (atomic_read(&list->count)) {
			__tasklet_schedule(list); /* disabled, keep for later */
			continue;
		}
		clear_bit(TASKLET_STATE_SCHED, &list->state);
		if (list->use_callback)
			list->callback(list);
		else
			list->func(list->data);
	}
}

static bool tasklets_wait(void)
{
	for (struct tasklet_struct *item = tasklets; item; item = item->next)
		if (!atomic_read(&item->count))
			return true;
	return false;
}

/* Work queues. A queue starts another worker when all of its workers are busy. */

static bool is_running(struct workqueue_struct *queue, struct work_struct *work)
{
	struct worker *worker;

	list_for_each_entry(worker, &queue->workers, node)
		if (worker->current_work == work)
			return true;
	return false;
}

/* A work item never runs twice at once, so skip one that is running. */
static struct work_struct *next_work(struct workqueue_struct *queue)
{
	struct work_struct *work;

	list_for_each_entry(work, &queue->work, entry)
		if (!is_running(queue, work))
			return work;
	return NULL;
}

static int worker_main(void *data)
{
	struct worker *worker = data;

	while (!kthread_should_stop()) {
		struct work_struct *work = next_work(worker->queue);

		if (!work) {
			worker->idle = true;
			set_current_state(TASK_IDLE);
			schedule();
			worker->idle = false;
			continue;
		}
		list_del_init(&work->entry);
		worker->current_work = work;
		clear_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work));
		work->func(work); /* may free the work item */
		worker->current_work = NULL;
		if (pcpu_hot.preempt_count)
			linux_stop("Work on %s returned with softirqs off",
				   worker->queue->name);
		__cond_resched();
	}
	return 0;
}

static void start_work(struct workqueue_struct *queue)
{
	struct worker *worker;
	struct task_struct *task;

	list_for_each_entry(worker, &queue->workers, node) {
		if (worker->idle) {
			worker->idle = false;
			wake_up_process(&worker->thread->task);
			return;
		}
	}
	if (queue->worker_count == queue->limit)
		return; /* A busy worker takes it next. */
	worker = kzalloc(sizeof(*worker), GFP_KERNEL);
	if (!worker)
		linux_stop("No memory for a worker on %s", queue->name);
	task = kthread_create_on_node(worker_main, worker, 0, "%s", queue->name);
	if (IS_ERR(task))
		linux_stop("No memory for a worker thread on %s", queue->name);
	worker->queue = queue;
	worker->thread = thread_of(task);
	list_add_tail(&worker->node, &queue->workers);
	queue->worker_count++;
	wake_up_process(task);
}

struct workqueue_struct *alloc_workqueue(const char *name, unsigned int flags, int limit, ...)
{
	struct workqueue_struct *queue = kzalloc(sizeof(*queue), GFP_KERNEL);
	va_list arguments;

	if (!queue)
		return NULL;
	INIT_LIST_HEAD(&queue->work);
	INIT_LIST_HEAD(&queue->workers);
	queue->limit = limit ? min(limit, MAX_WORKERS) : MAX_WORKERS;
	va_start(arguments, limit);
	vsnprintf(queue->name, sizeof(queue->name), name, arguments);
	va_end(arguments);
	return queue;
}

static void insert_work(struct workqueue_struct *queue, struct work_struct *work)
{
	list_add_tail(&work->entry, &queue->work);
	start_work(queue);
}

bool queue_work_on(int cpu, struct workqueue_struct *queue, struct work_struct *work)
{
	if (test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work)))
		return false;
	insert_work(queue, work);
	return true;
}

void delayed_work_timer_fn(struct timer_list *timer)
{
	struct delayed_work *delayed = from_timer(delayed, timer, timer);

	insert_work(delayed->wq, &delayed->work);
}

static void start_delayed(struct workqueue_struct *queue, struct delayed_work *delayed,
			  unsigned long delay)
{
	delayed->wq = queue;
	if (delay)
		mod_timer(&delayed->timer, jiffies + delay);
	else
		insert_work(queue, &delayed->work);
}

bool queue_delayed_work_on(int cpu, struct workqueue_struct *queue,
			   struct delayed_work *delayed, unsigned long delay)
{
	if (test_and_set_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(&delayed->work)))
		return false;
	start_delayed(queue, delayed, delay);
	return true;
}

static bool unqueue(struct work_struct *work)
{
	if (!test_and_clear_bit(WORK_STRUCT_PENDING_BIT, work_data_bits(work)))
		return false;
	list_del_init(&work->entry);
	return true;
}

bool cancel_delayed_work(struct delayed_work *delayed)
{
	timer_delete(&delayed->timer);
	return unqueue(&delayed->work);
}

bool mod_delayed_work_on(int cpu, struct workqueue_struct *queue,
			 struct delayed_work *delayed, unsigned long delay)
{
	bool pending = cancel_delayed_work(delayed);

	queue_delayed_work_on(cpu, queue, delayed, delay);
	return pending;
}

static bool runs_elsewhere(struct work_struct *work)
{
	struct thread *thread;

	/* Workers are the threads whose data is a struct worker. */
	list_for_each_entry(thread, &threads, node) {
		struct worker *worker = thread->data;

		if (thread->run == worker_main && worker->current_work == work &&
		    thread != this_thread())
			return true;
	}
	return false;
}

static bool wait_for_work(struct work_struct *work)
{
	bool waited = false;

	while (runs_elsewhere(work)) {
		sleep_us(50);
		waited = true;
	}
	return waited;
}

unsigned int work_busy(struct work_struct *work)
{
	return (work_pending(work) ? WORK_BUSY_PENDING : 0) |
	       (runs_elsewhere(work) ? WORK_BUSY_RUNNING : 0);
}

bool flush_work(struct work_struct *work)
{
	bool waited = false;

	while (work_pending(work) || runs_elsewhere(work)) {
		sleep_us(50);
		waited = true;
	}
	return waited;
}

bool flush_delayed_work(struct delayed_work *delayed)
{
	if (timer_delete(&delayed->timer))
		insert_work(delayed->wq, &delayed->work);
	return flush_work(&delayed->work);
}

bool cancel_work_sync(struct work_struct *work)
{
	bool pending = unqueue(work);

	wait_for_work(work);
	return pending;
}

bool cancel_delayed_work_sync(struct delayed_work *delayed)
{
	bool pending = cancel_delayed_work(delayed);

	wait_for_work(&delayed->work);
	return pending;
}

void __flush_workqueue(struct workqueue_struct *queue)
{
	struct worker *worker;
	bool busy;

	do {
		busy = !list_empty(&queue->work);
		list_for_each_entry(worker, &queue->workers, node)
			busy |= worker->current_work && worker->thread != this_thread();
		if (busy)
			sleep_us(50);
	} while (busy);
}

void destroy_workqueue(struct workqueue_struct *queue)
{
	struct worker *worker, *next;

	__flush_workqueue(queue);
	list_for_each_entry_safe(worker, next, &queue->workers, node) {
		kthread_stop(&worker->thread->task);
		kfree(worker);
	}
	kfree(queue);
}

void threads_start(void)
{
	started = now_us();
	jiffies = INITIAL_JIFFIES;
	coil = kzalloc(sizeof(*coil), GFP_KERNEL);
	if (!coil)
		linux_stop("No memory for the first Linux thread");
	strscpy(coil->task.comm, "coil");
	pcpu_hot.current_task = &coil->task;
	system_wq = alloc_workqueue("events", 0, 0);
	system_unbound_wq = alloc_workqueue("unbound", WQ_UNBOUND, 0);
	system_freezable_wq = system_wq;
	system_power_efficient_wq = system_wq;
	if (!system_wq || !system_unbound_wq)
		linux_stop("No memory for the Linux work queues");
}

void threads_run(u64 until)
{
	bool more;

	do {
		struct thread *thread, *next;
		u64 now = update_time();

		more = run_callbacks();
		pcpu_hot.preempt_count = SOFTIRQ_OFFSET;
		poll_interrupt();
		more |= run_timers();
		/*
		 * Polling the card always runs the driver's tasklet, so that alone
		 * is not progress. An event leaves packets or a thread to run.
		 */
		run_tasklets();
		more |= poll_packets();
		more |= tasklets_wait();
		pcpu_hot.preempt_count = 0;
		list_for_each_entry_safe(thread, next, &threads, node) {
			if (thread->finished && !thread->kept) {
				free_thread(thread);
			} else if (can_run(thread, now)) {
				run_thread(thread);
				update_time();
				more = true;
			}
		}
	} while (more && now_us() < until);
}
