// SPDX-License-Identifier: GPL-2.0-only
/* UML guest endpoints for host-owned, RAM-backed RGBA frames, input and sound. */
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <init.h>
#include <irq_kern.h>
#include <os.h>
#include "uml_mailbox.h"

#define FRAME_SIZE UML_FRAME_SIZE
#define HEADER_SIZE UML_HEADER
#define REQUESTED 1
#define READY 2

static int display_fd __initdata = -1;
static u8 *shared;
static DEFINE_MUTEX(producer);
static int input_fd = -1;
static int ready_fd = -1;
static unsigned int back = UML_BACK;
static DECLARE_WAIT_QUEUE_HEAD(input_wait);
static DEFINE_MUTEX(consumer);
static_assert(sizeof(struct uml_mailbox) <= UML_HEADER);

int uml_width __ro_after_init = UML_DEFAULT_WIDTH;
int uml_height __ro_after_init = UML_DEFAULT_HEIGHT;

static int __init size_setup(char *arg, int *add)
{
	int w, h;
	char extra;

	*add = 0;
	if (sscanf(arg, "%dx%d%c", &w, &h, &extra) != 2 || !UML_SIZE_VALID(w, h))
		return -EINVAL;
	uml_width = w;
	uml_height = h;
	return 0;
}
__uml_setup("uml_size=", size_setup,
"uml_size=<width>x<height>\n"
"    Set the Linux desktop and touch resolution (default 480x800).\n\n");

static int __init ready_setup(char *arg, int *add)
{
	*add = 0;
	if (kstrtoint(arg, 10, &ready_fd) || ready_fd < 3) {
		ready_fd = -1;
		return -EINVAL;
	}
	return 0;
}
__uml_setup("uml_ready_fd=", ready_setup,
"uml_ready_fd=<frame eventfd for triple-buffered display>\n\n");

static int __init input_setup(char *arg, int *add)
{
	*add = 0;
	if (kstrtoint(arg, 10, &input_fd) || input_fd < 3) {
		input_fd = -1;
		return -EINVAL;
	}
	return 0;
}
__uml_setup("uml_input_fd=", input_setup,
"uml_input_fd=<inherited input notification fd>\n\n");

static int audio_fd __initdata = -1;
static int sound_fd = -1;
static DEFINE_MUTEX(sound);

static int __init audio_setup(char *arg, int *add)
{
	*add = 0;
	if (kstrtoint(arg, 10, &audio_fd) || audio_fd < 3) {
		audio_fd = -1;
		return -EINVAL;
	}
	return 0;
}
__uml_setup("uml_audio_fd=", audio_setup,
"uml_audio_fd=<inherited pipe for 44.1 kHz stereo 16-bit samples>\n\n");

/* Never sleeps for room: the caller retries, so that it can also give up. */
static ssize_t audio_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *pos)
{
	/* A pipe takes this much whole or not at all, so samples stay aligned. */
	static u8 samples[4096];
	size_t len = min(count, sizeof(samples));
	int n;

	if (count % 4)
		return -EINVAL;
	if (!count)
		return 0;
	guard(mutex)(&sound);
	if (copy_from_user(samples, buf, len))
		return -EFAULT;
	do {
		n = os_write_file(sound_fd, samples, len);
	} while (n == -EINTR);
	return n;
}

int uml_sound_write(const void *samples, int len)
{
	int n;

	if (sound_fd < 0)
		return -ENODEV;
	guard(mutex)(&sound);
	do {
		n = os_write_file(sound_fd, samples, len);
	} while (n == -EINTR);
	return n;
}

static const struct file_operations audio_ops = {
	.open = nonseekable_open,
	.write = audio_write,
};

static struct miscdevice audio_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "uml-audio",
	.fops = &audio_ops,
	.mode = 0600,
};

static int __init audio_init(void)
{
	int err;

	if (audio_fd < 0)
		return 0;
	err = os_set_fd_block(audio_fd, 0);
	if (err)
		return err;
	sound_fd = audio_fd;
	return misc_register(&audio_dev);
}
device_initcall(audio_init);

static void (*input_wake)(void);

static irqreturn_t input_interrupt(int irq, void *data)
{
	char byte;
	int n;

	do {
		n = os_read_file(input_fd, &byte, 1);
		if (n == 1 && byte == 'r')
			uml_memory_pressure();
	} while (n > 0 || n == -EINTR);
	wake_up_interruptible(&input_wait);
	if (READ_ONCE(input_wake))
		input_wake();
	return IRQ_HANDLED;
}

/* The next command. Skips stale moves, never a key or touch boundary. */
static const char *input_peek(struct uml_mailbox *box, unsigned int head, unsigned int *tail)
{
	const char *event = box->events[*tail % UML_EVENTS];

	while (*tail + 1 != head && !strncmp(event, "move ", 5) &&
	       !strncmp(box->events[(*tail + 1) % UML_EVENTS], "move ", 5))
		event = box->events[++*tail % UML_EVENTS];
	return event;
}

bool uml_input_next(char *event)
{
	struct uml_mailbox *box = (void *)shared;
	unsigned int head, tail;

	guard(mutex)(&consumer);
	tail = READ_ONCE(box->tail);
	head = smp_load_acquire(&box->head);
	if (head == tail)
		return false;
	strscpy(event, input_peek(box, head, &tail), UML_EVENT_SIZE);
	smp_store_release(&box->tail, tail + 1);
	return true;
}

void uml_input_attach(void (*wake)(void))
{
	if (input_fd < 0 || !shared)
		return;
	WRITE_ONCE(input_wake, wake);
	wake();
}

/* Each read returns one command. */
static ssize_t input_read(struct file *file, char __user *buf,
			  size_t count, loff_t *pos)
{
	struct uml_mailbox *box = (void *)shared;
	unsigned int head, tail;
	const char *event;
	size_t len;
	int err;

	if (!count)
		return 0;
	guard(mutex)(&consumer);
	tail = READ_ONCE(box->tail);
	if (file->f_flags & O_NONBLOCK && smp_load_acquire(&box->head) == tail)
		return -EAGAIN;
	err = wait_event_interruptible(input_wait, smp_load_acquire(&box->head) != tail);
	if (err)
		return err;
	head = smp_load_acquire(&box->head);
	event = input_peek(box, head, &tail);
	len = strnlen(event, UML_EVENT_SIZE);
	if (count < len)
		return -EMSGSIZE;
	if (copy_to_user(buf, event, len))
		return -EFAULT;
	smp_store_release(&box->tail, tail + 1);
	return len;
}

static const struct file_operations input_ops = {
	.open = nonseekable_open,
	.read = input_read,
};

static struct miscdevice input_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "uml-input",
	.fops = &input_ops,
	.mode = 0600,
};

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
	/* 2 means that a back buffer is always available; no host request needed. */
	u8 requested = ready_fd >= 0 ? 2 : smp_load_acquire(shared) == REQUESTED;

	if (!count)
		return 0;
	return put_user(requested, buf) ? -EFAULT : 1;
}

static u8 *back_frame(void)
{
	return shared + HEADER_SIZE + back * FRAME_SIZE;
}

/* Shows the back frame, reclaiming only one the host isn't reading. */
static int publish(void)
{
	struct uml_mailbox *box = (void *)shared;
	unsigned int old = xchg(&box->middle, back | UML_DIRTY);
	u64 one = 1;
	int n;

	back = old & ~UML_DIRTY;
	if (WARN_ON_ONCE(back >= 3))
		back = UML_BACK;
	if (!(old & UML_DIRTY)) {
		do {
			n = os_write_file(ready_fd, &one, sizeof(one));
		} while (n == -EINTR);
		if (n != sizeof(one) && n != -EAGAIN)
			return -EIO;
	}
	return 0;
}

int uml_display_publish(void (*draw)(void *frame, void *data), void *data)
{
	if (!shared || ready_fd < 0)
		return -ENODEV;
	guard(mutex)(&producer);
	draw(back_frame(), data);
	return publish();
}

static ssize_t display_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *pos)
{
	if (count != FRAME_SIZE)
		return -EINVAL;
	guard(mutex)(&producer);
	if (ready_fd >= 0) {
		int err;

		if (copy_from_user(back_frame(), buf, FRAME_SIZE))
			return -EFAULT;
		err = publish();
		return err ? err : FRAME_SIZE;
	}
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
	size_t size = ready_fd >= 0 ? UML_VIDEO_SIZE : HEADER_SIZE + FRAME_SIZE;
	int err;

	if (display_fd < 0)
		return 0;
	if (os_stat_fd(display_fd, &st) || st.ust_size != size)
		return -EINVAL;
	shared = os_mmap_rw_shared(display_fd, st.ust_size);
	os_close_file(display_fd);
	if (!shared)
		return -ENOMEM;
	err = misc_register(&display_dev);
	if (err) {
		os_unmap_memory(shared, st.ust_size);
		return err;
	}
	pr_info("uml-display: shared framebuffer ready\n");
	if (input_fd >= 0) {
		int irq;

		err = os_set_fd_block(input_fd, 0);
		if (err)
			return err;
		irq = um_request_irq(UM_IRQ_ALLOC, input_fd, IRQ_READ,
				     input_interrupt, 0, "uml-input", &input_dev);
		if (irq < 0)
			return irq;
		err = misc_register(&input_dev);
		if (err)
			um_free_irq(irq, &input_dev);
	}
	return err;
}
device_initcall(display_init);
