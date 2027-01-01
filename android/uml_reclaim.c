// SPDX-License-Identifier: GPL-2.0-only
/* Release host backing while the guest allocator has isolated these free blocks. */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/memcontrol.h>
#include <linux/swap.h>
#include <linux/vmstat.h>
#include <linux/page_reporting.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sched.h>
#include <init.h>
#include <mem.h>
#include <os.h>
#include "uml_mailbox.h"

static bool enabled __initdata;
static bool failed;
static bool active;
static atomic_long_t trims = ATOMIC_LONG_INIT(0);
static atomic_long_t trimmed = ATOMIC_LONG_INIT(0);

static int show_memory(struct seq_file *out, void *unused)
{
	struct uml_stat st;
	struct sysinfo swap = {};
	unsigned long long offset;
	int fd = phys_mapping(0, &offset);

	if (fd < 0 || os_stat_fd(fd, &st))
		return -EIO;
	si_swapinfo(&swap);
	seq_printf(out, "%llu %llu %ld %d %ld %ld %lu %lu\n", st.ust_blocks / 2, st.ust_size >> 10,
		   si_mem_available() * (PAGE_SIZE / 1024L), active && !READ_ONCE(failed),
		   atomic_long_read(&trims), atomic_long_read(&trimmed),
		   (swap.totalswap - swap.freeswap) * (PAGE_SIZE / 1024),
		   swap.totalswap * (PAGE_SIZE / 1024));
	return 0;
}

static int __init reclaim_setup(char *arg, int *add)
{
	*add = 0;
	return kstrtobool(arg, &enabled);
}
__uml_setup("uml_reclaim=", reclaim_setup,
"uml_reclaim=1\n"
"    Return unused physical RAM to the host without reducing the guest limit.\n\n");

static int release_blocks(struct page_reporting_dev_info *dev,
			  struct scatterlist *list, unsigned int count)
{
	struct scatterlist *sg;
	unsigned int i;

	if (failed)
		return -EOPNOTSUPP;
	for_each_sg(list, sg, count, i) {
		int err = os_drop_memory(sg_virt(sg), sg->length);

		if (err) {
			pr_warn("uml-reclaim: host release failed (%d); disabling\n", err);
			WRITE_ONCE(failed, true);
			return err;
		}
		cond_resched();
	}
	return 0;
}

static struct page_reporting_dev_info reporting = {
	.report = release_blocks,
	.order = 4, /* 64 KiB on the 4 KiB guest; avoid chasing individual frees. */
};

/* A host pressure notification is a hint, never a request to pin pages or
 * force the guest to swap. Keep a reserve of inactive file cache. */
static void trim_cache(struct work_struct *work)
{
	unsigned long cached = global_node_page_state(NR_INACTIVE_FILE);
	unsigned long reserve = min_t(unsigned long, totalram_pages() / 16, SZ_64M / PAGE_SIZE);
	unsigned long target, freed;
	int swappiness = 0;

	atomic_long_inc(&trims);
	if (READ_ONCE(failed) || mem_cgroup_disabled() || cached <= reserve)
		return;
	target = min_t(unsigned long, (cached - reserve) / 2, SZ_16M / PAGE_SIZE);
	if (target < SZ_1M / PAGE_SIZE)
		return;
	freed = try_to_free_mem_cgroup_pages(root_mem_cgroup, target, GFP_NOIO,
					     MEMCG_RECLAIM_PROACTIVE, &swappiness);
	atomic_long_add(freed * (PAGE_SIZE / 1024), &trimmed);
	pr_info("uml-reclaim: pressure trim freed %lu KiB of guest memory\n",
		freed * (PAGE_SIZE / 1024));
}
static DECLARE_WORK(trim_work, trim_cache);

void uml_memory_pressure(void)
{
	if (READ_ONCE(active))
		schedule_work(&trim_work);
}

static int __init reclaim_init(void)
{
	int err;

	proc_create_single("uml_ram", 0400, NULL, show_memory);
	if (!enabled || !can_drop_memory())
		return 0;
	err = page_reporting_register(&reporting);
	if (!err) {
		WRITE_ONCE(active, true);
		pr_info("uml-reclaim: free page reporting active\n");
	}
	return err;
}
late_initcall(reclaim_init);
