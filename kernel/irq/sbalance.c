// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2023-2024 Sultan Alsawaf <sultan@kerneltoast.com>.
 */

/**
 * DOC: SBalance description
 *
 * This is a simple IRQ balancer that polls every X number of milliseconds and
 * moves IRQs from the most interrupt-heavy CPU to the least interrupt-heavy
 * CPUs until the heaviest CPU is no longer the heaviest. IRQs are only moved
 * from one source CPU to any number of destination CPUs per balance run.
 * Balancing is skipped if the gap between the most interrupt-heavy CPU and the
 * least interrupt-heavy CPU is below the configured threshold of interrupts.
 *
 * The heaviest IRQs are targeted for migration in order to reduce the number of
 * IRQs to migrate. If moving an IRQ would reduce overall balance, then it won't
 * be migrated.
 *
 * The most interrupt-heavy CPU is calculated by scaling the number of new
 * interrupts on that CPU to the CPU's current capacity. This way, interrupt
 * heaviness takes into account factors such as thermal pressure and time spent
 * processing interrupts rather than just the sheer number of them. This also
 * makes SBalance aware of CPU asymmetry, where different CPUs can have
 * different performance capacities and be proportionally balanced.
 */

#define pr_fmt(fmt) "sbalance: " fmt

#include <linux/cpu.h>
#include <linux/freezer.h>
#include <linux/irq.h>
#include <linux/kthread.h>
#include <linux/list_sort.h>
#include <linux/math64.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/sched/cputime.h>
#include "../sched/sched.h"
#include "internals.h"

/* Perform IRQ balancing every POLL_MS milliseconds */
#define POLL_MS CONFIG_IRQ_SBALANCE_POLL_MSEC

/*
 * There needs to be a difference of at least this many new interrupts between
 * the heaviest and least-heavy CPUs during the last polling window in order for
 * balancing to occur. This is to avoid balancing when the system is quiet.
 *
 * This threshold is compared to the _scaled_ interrupt counts per CPU; i.e.,
 * the number of interrupts scaled to the CPU's capacity.
 */
#define IRQ_SCALED_THRESH CONFIG_IRQ_SBALANCE_THRESH

struct bal_irq {
	struct list_head node;
	struct list_head move_node;
	struct rcu_head rcu;
	struct irq_desc *desc;
	unsigned int delta_nr;
	unsigned int old_nr;
	int prev_cpu;
	cpumask_t affinity;
};

struct bal_domain {
	struct list_head movable_irqs;
	unsigned long old_total;
	u64 intrs;
	int cpu;
};

static LIST_HEAD(bal_irq_list);
static DEFINE_SPINLOCK(bal_irq_lock);
static DEFINE_PER_CPU(struct bal_domain, balance_data);
static DEFINE_PER_CPU(unsigned long, cpu_cap);
static cpumask_t cpu_exclude_mask __read_mostly;
static DEFINE_MUTEX(sbalance_mutex);
static DECLARE_WAIT_QUEUE_HEAD(sbalance_waitq);
static struct task_struct *sbalance_task;
static bool sbalance_enabled = true;
static bool sbalance_stats_stale = true;

static int sbalance_set_enabled(const char *val, const struct kernel_param *kp)
{
	struct task_struct *task;
	bool was_enabled, changed;
	int ret;

	/* Wait for any in-flight pass before disabling IRQ migration. */
	mutex_lock(&sbalance_mutex);
	was_enabled = sbalance_enabled;
	ret = param_set_bool(val, kp);
	changed = !ret && was_enabled != sbalance_enabled;
	if (changed)
		sbalance_stats_stale = true;
	mutex_unlock(&sbalance_mutex);
	if (ret || !changed)
		return ret;

	wake_up_all(&sbalance_waitq);
	task = READ_ONCE(sbalance_task);
	if (task)
		wake_up_process(task);
	return 0;
}

static const struct kernel_param_ops sbalance_enabled_ops = {
	.set = sbalance_set_enabled,
	.get = param_get_bool,
};
module_param_cb(enabled, &sbalance_enabled_ops, &sbalance_enabled, 0644);
MODULE_PARM_DESC(enabled, "Enable SBalance IRQ migration");

void sbalance_desc_add(struct irq_desc *desc)
{
	struct bal_irq *bi;

	bi = kmalloc(sizeof(*bi), GFP_KERNEL);
	if (WARN_ON(!bi))
		return;

	*bi = (typeof(*bi)){ .desc = desc };
	spin_lock(&bal_irq_lock);
	list_add_tail_rcu(&bi->node, &bal_irq_list);
	spin_unlock(&bal_irq_lock);
}

void sbalance_desc_del(struct irq_desc *desc)
{
	struct bal_irq *bi;

	spin_lock(&bal_irq_lock);
	list_for_each_entry(bi, &bal_irq_list, node) {
		if (bi->desc == desc) {
			list_del_rcu(&bi->node);
			kfree_rcu(bi, rcu);
			break;
		}
	}
	spin_unlock(&bal_irq_lock);
}

static int bal_irq_move_node_cmp(void *priv, struct list_head *lhs_p, struct list_head *rhs_p)
{
	const struct bal_irq *lhs = list_entry(lhs_p, typeof(*lhs), move_node);
	const struct bal_irq *rhs = list_entry(rhs_p, typeof(*rhs), move_node);

	return (lhs->delta_nr < rhs->delta_nr) -
		(lhs->delta_nr > rhs->delta_nr);
}

static unsigned int sbalance_irq_cpu(struct irq_desc *desc)
{
	const struct cpumask *mask;
	unsigned int cpu;

	lockdep_assert_held(&desc->lock);
	if (irqd_is_setaffinity_pending(&desc->irq_data))
		return nr_cpu_ids;

	mask = irq_data_get_effective_affinity_mask(&desc->irq_data);
	if (cpumask_weight(mask) != 1)
		return nr_cpu_ids;

	cpu = cpumask_first(mask);
	return cpumask_test_cpu(cpu, cpu_active_mask) ? cpu : nr_cpu_ids;
}

static void sbalance_reset_irq_stats(struct bal_irq *bi)
{
	struct irq_desc *desc = bi->desc;

	lockdep_assert_held(&desc->lock);
	bi->prev_cpu = sbalance_irq_cpu(desc);
	bi->old_nr = bi->prev_cpu < nr_cpu_ids ?
		READ_ONCE(*per_cpu_ptr(desc->kstat_irqs, bi->prev_cpu)) : 0;
	cpumask_copy(&bi->affinity, desc->irq_common_data.affinity);
}

/* Returns false if this IRQ should be totally ignored for this balancing run */
static bool update_irq_data(struct bal_irq *bi, int *cpu)
{
	struct irq_desc *desc = bi->desc;
	unsigned int old_nr = bi->old_nr;
	int prev_cpu = bi->prev_cpu;

	/*
	 * Follow the irqchip's actual route without narrowing the requested
	 * affinity. IRQs routed to multiple CPUs are outside this balancer's
	 * single-source accounting model.
	 */
	raw_spin_lock_irq(&desc->lock);
	sbalance_reset_irq_stats(bi);
	*cpu = bi->prev_cpu;
	raw_spin_unlock_irq(&desc->lock);
	if (*cpu >= nr_cpu_ids || *cpu != prev_cpu)
		return false;

	/*
	 * Counter baselines are valid only for the same effective CPU. Ignore
	 * a reset or wrap instead of treating it as a large new IRQ burst.
	 */
	if (bi->old_nr <= old_nr)
		return false;

	/* Calculate the number of new interrupts on this CPU from this IRQ */
	bi->delta_nr = bi->old_nr - old_nr;
	return true;
}

static int move_irq_to_cpu(struct bal_irq *bi, int cpu)
{
	struct irq_desc *desc = bi->desc;
	int prev_cpu, ret;

	/* Set the affinity if it wasn't changed since we looked at it */
	raw_spin_lock_irq(&desc->lock);
	prev_cpu = sbalance_irq_cpu(desc);
	if (prev_cpu < nr_cpu_ids && prev_cpu == bi->prev_cpu &&
	    __irq_can_set_affinity(desc) &&
	    !irqd_affinity_is_managed(&desc->irq_data) &&
	    cpumask_equal(&bi->affinity, desc->irq_common_data.affinity) &&
	    !cpumask_equal(&bi->affinity, cpumask_of(cpu))) {
		ret = irq_set_affinity_locked(&desc->irq_data, cpumask_of(cpu),
					      false);
	} else {
		ret = -EINVAL;
	}
	sbalance_reset_irq_stats(bi);
	/* A successful request may still be pending in the irqchip. */
	if (!ret && bi->prev_cpu != cpu)
		ret = -EINVAL;
	raw_spin_unlock_irq(&desc->lock);

	if (!ret) {
		pr_debug("Moved IRQ%d (CPU%d -> CPU%d)\n",
			 irq_desc_get_irq(desc), prev_cpu, cpu);
	}
	return ret;
}

static u64 scale_intrs(u64 intrs, int cpu)
{
	/* Scale the number of interrupts to this CPU's current capacity */
	return div_u64(intrs * SCHED_CAPACITY_SCALE, per_cpu(cpu_cap, cpu));
}

/* Returns true if IRQ balancing should stop */
static bool find_min_bd(const cpumask_t *mask, u64 max_intrs,
			struct bal_domain **min_bd)
{
	u64 intrs, min_intrs = U64_MAX;
	struct bal_domain *bd;
	int cpu;

	for_each_cpu(cpu, mask) {
		bd = per_cpu_ptr(&balance_data, cpu);
		intrs = scale_intrs(bd->intrs, bd->cpu);

		/* Terminate when the formerly-max CPU isn't the max anymore */
		if (intrs > max_intrs)
			return true;

		/* Don't consider moving IRQs to this CPU if it's excluded */
		if (cpumask_test_cpu(cpu, &cpu_exclude_mask) || cpu_isolated(cpu))
			continue;

		/* Find the CPU with the lowest relative number of interrupts */
		if (intrs < min_intrs) {
			min_intrs = intrs;
			*min_bd = bd;
		}
	}

	/* No CPUs available to move IRQs onto */
	if (min_intrs == U64_MAX)
		return true;

	/* Don't balance if IRQs are already balanced evenly enough */
	return max_intrs - min_intrs < IRQ_SCALED_THRESH;
}

static void balance_irqs(void)
{
	static cpumask_t cpus;
	struct bal_domain *bd, *max_bd, *min_bd;
	u64 intrs, max_intrs;
	bool moved_irq = false;
	struct bal_irq *bi;
	int cpu;

	/* WALT isolation uses the CPU maps lock without offlining CPUs. */
	cpu_maps_update_begin();
	cpus_read_lock();
	rcu_read_lock();

	/* Find the available CPUs for balancing, if there are any */
	cpumask_copy(&cpus, cpu_active_mask);
	if (unlikely(cpumask_weight(&cpus) <= 1))
		goto unlock;

	for_each_cpu(cpu, &cpus) {
		/*
		 * Get the current capacity for each CPU. This is adjusted for
		 * time spent processing IRQs, RT-task time, and thermal
		 * pressure. We don't exclude time spent processing IRQs when
		 * balancing because balancing is only done using interrupt
		 * counts rather than time spent in interrupts. That way, time
		 * spent processing each interrupt is considered when balancing.
		 */
		per_cpu(cpu_cap, cpu) = READ_ONCE(cpu_rq(cpu)->cpu_capacity);

		/* Get the number of new interrupts on this CPU */
		bd = per_cpu_ptr(&balance_data, cpu);
		bd->intrs = kstat_cpu_irqs_sum(cpu) - bd->old_total;
		bd->old_total += bd->intrs;
	}

	list_for_each_entry_rcu(bi, &bal_irq_list, node) {
		/* Consider this IRQ for balancing if it's movable */
		if (!__irq_can_set_affinity(bi->desc) ||
		    irqd_affinity_is_managed(&bi->desc->irq_data))
			continue;

		if (!update_irq_data(bi, &cpu))
			continue;

		/* Add this IRQ to its CPU's list of movable IRQs */
		bd = per_cpu_ptr(&balance_data, cpu);
		list_add_tail(&bi->move_node, &bd->movable_irqs);
	}

	/* Find the most interrupt-heavy CPU with movable IRQs */
	while (1) {
		max_intrs = 0;
		for_each_cpu(cpu, &cpus) {
			bd = per_cpu_ptr(&balance_data, cpu);
			intrs = scale_intrs(bd->intrs, bd->cpu);
			if (intrs > max_intrs) {
				max_intrs = intrs;
				max_bd = bd;
			}
		}

		/* No balancing to do if there aren't any movable IRQs */
		if (unlikely(!max_intrs))
			goto unlock;

		/* Ensure the heaviest CPU has IRQs which can be moved away */
		if (!list_empty(&max_bd->movable_irqs))
			break;

try_next_heaviest:
		/*
		 * If the heaviest CPU has no movable IRQs then it can neither
		 * receive IRQs nor give IRQs. Exclude it from balancing so the
		 * remaining CPUs can be balanced, if there are any.
		 */
		if (cpumask_weight(&cpus) == 2)
			goto unlock;

		__cpumask_clear_cpu(max_bd->cpu, &cpus);
	}

	/* Find the CPU with the lowest relative interrupt count */
	if (find_min_bd(&cpus, max_intrs, &min_bd))
		goto unlock;

	/* Sort movable IRQs in descending order of number of new interrupts */
	list_sort(NULL, &max_bd->movable_irqs, bal_irq_move_node_cmp);

	/* Push IRQs away from the heaviest CPU to the least-heavy CPUs */
	list_for_each_entry(bi, &max_bd->movable_irqs, move_node) {
		/* Skip this IRQ if it would just overload the target CPU */
		intrs = scale_intrs(min_bd->intrs + bi->delta_nr, min_bd->cpu);
		if (intrs >= max_intrs)
			continue;

		/* Try to migrate this IRQ, or skip it if migration fails */
		if (move_irq_to_cpu(bi, min_bd->cpu))
			continue;

		/* Keep track of whether or not any IRQs are moved */
		moved_irq = true;

		/*
		 * Update the counts and recalculate the max scaled count. The
		 * balance domain's delta interrupt count could be lower than
		 * the sum of new interrupts counted for each IRQ, since they're
		 * measured using different counters.
		 */
		min_bd->intrs += bi->delta_nr;
		max_bd->intrs -= min_t(u64, bi->delta_nr, max_bd->intrs);
		max_intrs = scale_intrs(max_bd->intrs, max_bd->cpu);

		/* Recheck for the least-heavy CPU since it may have changed */
		if (find_min_bd(&cpus, max_intrs, &min_bd))
			break;
	}

	/*
	 * If the heaviest CPU has movable IRQs which can't actually be moved,
	 * then ignore it and try balancing the next heaviest CPU.
	 */
	if (!moved_irq)
		goto try_next_heaviest;
unlock:
	rcu_read_unlock();
	cpus_read_unlock();
	cpu_maps_update_done();

	/* Reset each balance domain for the next run */
	for_each_possible_cpu(cpu) {
		bd = per_cpu_ptr(&balance_data, cpu);
		INIT_LIST_HEAD(&bd->movable_irqs);
		bd->intrs = 0;
	}
}

static void sbalance_reset_stats(void)
{
	struct bal_irq *bi;
	int cpu;

	lockdep_assert_held(&sbalance_mutex);
	cpu_maps_update_begin();
	cpus_read_lock();
	rcu_read_lock();
	for_each_possible_cpu(cpu)
		per_cpu(balance_data, cpu).old_total = kstat_cpu_irqs_sum(cpu);

	list_for_each_entry_rcu(bi, &bal_irq_list, node) {
		raw_spin_lock_irq(&bi->desc->lock);
		sbalance_reset_irq_stats(bi);
		raw_spin_unlock_irq(&bi->desc->lock);
	}
	rcu_read_unlock();
	cpus_read_unlock();
	cpu_maps_update_done();
}

struct process_timer {
	struct timer_list timer;
	struct task_struct *task;
};

static void process_timeout(struct timer_list *t)
{
	struct process_timer *timeout = from_timer(timeout, t, timer);

	wake_up_process(timeout->task);
}

static void sbalance_wait(long poll_jiffies)
{
	struct process_timer timer;

	/*
	 * Open code freezable_schedule_timeout_interruptible() in order to
	 * make the timer deferrable, so that it doesn't kick CPUs out of idle.
	 */
	freezer_do_not_count();
	set_current_state(TASK_IDLE);
	timer.task = current;
	timer_setup_on_stack(&timer.timer, process_timeout, TIMER_DEFERRABLE);
	timer.timer.expires = jiffies + poll_jiffies;
	add_timer(&timer.timer);
	if (READ_ONCE(sbalance_enabled) && !READ_ONCE(sbalance_stats_stale))
		schedule();
	__set_current_state(TASK_RUNNING);
	del_singleshot_timer_sync(&timer.timer);
	destroy_timer_on_stack(&timer.timer);
	freezer_count();
}

static int __noreturn sbalance_thread(void *data)
{
	long poll_jiffies = msecs_to_jiffies(POLL_MS);
	struct bal_domain *bd;
	int cpu;

	/* Parse the list of CPUs to exclude, if any */
	if (cpulist_parse(CONFIG_SBALANCE_EXCLUDE_CPUS, &cpu_exclude_mask))
		cpu_exclude_mask = CPU_MASK_NONE;

	/* Initialize the data used for balancing */
	for_each_possible_cpu(cpu) {
		bd = per_cpu_ptr(&balance_data, cpu);
		INIT_LIST_HEAD(&bd->movable_irqs);
		bd->cpu = cpu;
	}

	set_freezable();
	while (1) {
		wait_event_freezable(sbalance_waitq,
				    READ_ONCE(sbalance_enabled));
		mutex_lock(&sbalance_mutex);
		if (sbalance_enabled) {
			if (sbalance_stats_stale) {
				sbalance_reset_stats();
				sbalance_stats_stale = false;
			} else {
				balance_irqs();
			}
		}
		mutex_unlock(&sbalance_mutex);
		sbalance_wait(poll_jiffies);
	}
}

static int __init sbalance_init(void)
{
	struct task_struct *task;

	task = kthread_run(sbalance_thread, NULL, "sbalanced");
	if (IS_ERR(task))
		return PTR_ERR(task);
	WRITE_ONCE(sbalance_task, task);
	return 0;
}
late_initcall(sbalance_init);
