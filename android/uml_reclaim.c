// SPDX-License-Identifier: GPL-2.0-only
/* Release host backing while the guest allocator has isolated these free blocks. */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/page_reporting.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sched.h>
#include <init.h>
#include <mem.h>
#include <os.h>

static bool enabled __initdata;
static bool failed;
static bool active;

static int show_memory(struct seq_file *out, void *unused)
{
	struct uml_stat st;
	unsigned long long offset;
	int fd = phys_mapping(0, &offset);

	if (fd < 0 || os_stat_fd(fd, &st))
		return -EIO;
	seq_printf(out, "%llu %llu %ld %d\n", st.ust_blocks / 2, st.ust_size >> 10,
		   si_mem_available() * (PAGE_SIZE / 1024L), active && !READ_ONCE(failed));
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

static int __init reclaim_init(void)
{
	int err;

	proc_create_single("uml_ram", 0400, NULL, show_memory);
	if (!enabled || !can_drop_memory())
		return 0;
	err = page_reporting_register(&reporting);
	if (!err) {
		active = true;
		pr_info("uml-reclaim: free page reporting active\n");
	}
	return err;
}
late_initcall(reclaim_init);
