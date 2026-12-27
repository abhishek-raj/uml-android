// SPDX-License-Identifier: GPL-2.0-only
/* UML guest endpoint for a single host-owned, RAM-backed RGBA frame. */
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <init.h>
#include <os.h>

#define FRAME_SIZE (480 * 800 * 4)
#define HEADER_SIZE 4096
#define REQUESTED 1
#define READY 2

static int display_fd __initdata = -1;
static u8 *shared;
static DEFINE_MUTEX(producer);

static int __init display_setup(char *arg, int *add)
{
	*add = 0;
	if (kstrtoint(arg, 10, &display_fd) || display_fd < 3) {
		display_fd = -1;
		return -EINVAL;
	}
	return 0;
}
__uml_setup("uml_display_fd=", display_setup,
"uml_display_fd=<inherited shared framebuffer fd>\n\n");

static ssize_t display_read(struct file *file, char __user *buf,
			    size_t count, loff_t *pos)
{
	u8 requested = smp_load_acquire(shared) == REQUESTED;

	if (!count)
		return 0;
	return put_user(requested, buf) ? -EFAULT : 1;
}

static ssize_t display_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *pos)
{
	if (count != FRAME_SIZE)
		return -EINVAL;
	guard(mutex)(&producer);
	if (smp_load_acquire(shared) != REQUESTED)
		return -EAGAIN;
	if (copy_from_user(shared + HEADER_SIZE, buf, FRAME_SIZE))
		return -EFAULT;
	/* The host snapshots the complete frame before requesting another. */
	smp_store_release(shared, READY);
	return FRAME_SIZE;
}

static const struct file_operations display_ops = {
	.open = nonseekable_open,
	.read = display_read,
	.write = display_write,
};

static struct miscdevice display_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "uml-display",
	.fops = &display_ops,
	.mode = 0600,
};

static int __init display_init(void)
{
	struct uml_stat st;
	int err;

	if (display_fd < 0)
		return 0;
	if (os_stat_fd(display_fd, &st) || st.ust_size != HEADER_SIZE + FRAME_SIZE)
		return -EINVAL;
	shared = os_mmap_rw_shared(display_fd, st.ust_size);
	os_close_file(display_fd);
	if (!shared)
		return -ENOMEM;
	err = misc_register(&display_dev);
	if (err)
		os_unmap_memory(shared, st.ust_size);
	else
		pr_info("uml-display: shared framebuffer ready\n");
	return err;
}
device_initcall(display_init);
