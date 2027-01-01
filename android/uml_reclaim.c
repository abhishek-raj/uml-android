// SPDX-License-Identifier: GPL-2.0-only
/* Release host backing while the guest allocator has isolated these free blocks. */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/page_reporting.h>
#include <linux/sched.h>
#include <init.h>
#include <os.h>

static bool enabled __initdata;
static bool failed;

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
			failed = true;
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

	if (!enabled || !can_drop_memory())
		return 0;
	err = page_reporting_register(&reporting);
	if (!err)
		pr_info("uml-reclaim: free page reporting active\n");
	return err;
}
late_initcall(reclaim_init);
