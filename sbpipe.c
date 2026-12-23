// SPDX-License-Identifier: GPL-2.0
/* Derived from Lab4/Ex2/simplebuf.c and the Lecture 9 two-device example. */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>

#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define SBPIPE_ATOMIC 64
#define SBPIPE_MINORS 2

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "FIFO size per minor in bytes (minimum 64)");

struct sbpipe_dev {
	u8 *ring;
	size_t head;
	size_t tail;
	size_t used;
	unsigned int writers;
	struct mutex lock;
	wait_queue_head_t readers;
	wait_queue_head_t space;
	struct cdev cdev;
};

static struct sbpipe_dev devices[SBPIPE_MINORS];
static dev_t base_dev;
static struct class *sbpipe_class;

static int sbpipe_open(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev = container_of(inode->i_cdev, struct sbpipe_dev, cdev);

	file->private_data = dev;
	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->writers, dev->writers + 1);
		mutex_unlock(&dev->lock);
	}
	return stream_open(inode, file);
}

static int sbpipe_release(struct inode *inode, struct file *file)
{
	struct sbpipe_dev *dev = file->private_data;

	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->writers, dev->writers - 1);
		mutex_unlock(&dev->lock);
		wake_up_interruptible(&dev->readers);
	}
	return 0;
}

static ssize_t sbpipe_read(struct file *file, char __user *buf, size_t len,
			   loff_t *pos)
{
	struct sbpipe_dev *dev = file->private_data;
	size_t first, n;
	ssize_t ret;
#ifdef SBPIPE_TEST_SKIP_RELOCK
	bool after_wait = false;
#endif

	if (!len)
		return 0;
	for (;;) {
		bool held = false;

#ifdef SBPIPE_TEST_SKIP_RELOCK
		if (!after_wait)
#endif
		{
			if (mutex_lock_interruptible(&dev->lock))
				return -ERESTARTSYS;
			held = true;
		}
		/* Per-call acquisition witness: no FIFO access before this check. */
		if (!held) {
			pr_info("sbpipe: read guard: mutex acquisition missing after wake\n");
			return -EIO;
		}
		if (dev->used)
			break;
		ret = dev->writers ? -EAGAIN : 0;
		mutex_unlock(&dev->lock);
		if (!ret || (file->f_flags & O_NONBLOCK))
			return ret;
		if (wait_event_interruptible(dev->readers,
				READ_ONCE(dev->used) || !READ_ONCE(dev->writers)))
			return -ERESTARTSYS;
#ifdef SBPIPE_TEST_SKIP_RELOCK
		after_wait = true;
#endif
	}

	n = min(len, dev->used);
	first = min(n, capacity - dev->head);
	if (copy_to_user(buf, dev->ring + dev->head, first) ||
	    copy_to_user(buf + first, dev->ring, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
	dev->head = (dev->head + n) % capacity;
	WRITE_ONCE(dev->used, dev->used - n);
	mutex_unlock(&dev->lock);
	wake_up_interruptible(&dev->space);
	return n;
}

static ssize_t sbpipe_write(struct file *file, const char __user *buf,
			    size_t len, loff_t *pos)
{
	struct sbpipe_dev *dev = file->private_data;
	size_t need = len <= SBPIPE_ATOMIC ? len : 1;
	size_t first, n;

	if (!len)
		return 0;
	for (;;) {
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
		if (capacity - dev->used >= need)
			break;
		mutex_unlock(&dev->lock);
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->space,
				capacity - READ_ONCE(dev->used) >= need))
			return -ERESTARTSYS;
	}

	n = min(len, capacity - dev->used);
	first = min(n, capacity - dev->tail);
	/* Copy only to free slots. Publish them after both copies succeed. */
	if (copy_from_user(dev->ring + dev->tail, buf, first) ||
	    copy_from_user(dev->ring, buf + first, n - first)) {
		mutex_unlock(&dev->lock);
		return -EFAULT;
	}
	dev->tail = (dev->tail + n) % capacity;
	WRITE_ONCE(dev->used, dev->used + n);
	mutex_unlock(&dev->lock);
	wake_up_interruptible(&dev->readers);
	return n;
}

static __poll_t sbpipe_poll(struct file *file, poll_table *wait)
{
	struct sbpipe_dev *dev = file->private_data;
	__poll_t ready = 0;

	poll_wait(file, &dev->readers, wait);
	poll_wait(file, &dev->space, wait);
	mutex_lock(&dev->lock);
	if (dev->used)
		ready |= EPOLLIN | EPOLLRDNORM;
	if (dev->used < capacity)
		ready |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);
	return ready;
}

static const struct file_operations sbpipe_fops = {
	.owner = THIS_MODULE,
	.open = sbpipe_open,
	.release = sbpipe_release,
	.read = sbpipe_read,
	.write = sbpipe_write,
	.poll = sbpipe_poll,
};

/* Remove only minors for which both cdev_add and device_create succeeded. */
static void sbpipe_remove_devices(unsigned int count)
{
	while (count) {
		count--;
		device_destroy(sbpipe_class, base_dev + count);
		cdev_del(&devices[count].cdev);
		kvfree(devices[count].ring);
	}
}

static int __init sbpipe_init(void)
{
	unsigned int i;
	int ret;

	if (capacity < SBPIPE_ATOMIC)
		return -EINVAL;

	ret = alloc_chrdev_region(&base_dev, 0, SBPIPE_MINORS, "sbpipe");
	if (ret)
		return ret;

	sbpipe_class = class_create("sbpipe");
	if (IS_ERR(sbpipe_class)) {
		ret = PTR_ERR(sbpipe_class);
		goto err_region;
	}

	for (i = 0; i < SBPIPE_MINORS; i++) {
		struct cdev *cdev = &devices[i].cdev;
		struct device *node;

		devices[i].ring = kvmalloc(capacity, GFP_KERNEL);
		if (!devices[i].ring) {
			ret = -ENOMEM;
			goto err_devices;
		}
		mutex_init(&devices[i].lock);
		init_waitqueue_head(&devices[i].readers);
		init_waitqueue_head(&devices[i].space);
		cdev_init(cdev, &sbpipe_fops);
		cdev->owner = THIS_MODULE;
		ret = cdev_add(cdev, base_dev + i, 1);
		if (ret) {
			kvfree(devices[i].ring);
			goto err_devices;
		}

		node = device_create(sbpipe_class, NULL, base_dev + i, NULL,
				     "sbpipe%u", i);
		if (IS_ERR(node)) {
			ret = PTR_ERR(node);
			cdev_del(cdev);
			kvfree(devices[i].ring);
			goto err_devices;
		}
	}

	pr_info("sbpipe: registered %u devices on major %u\n",
		SBPIPE_MINORS, MAJOR(base_dev));
	return 0;

err_devices:
	sbpipe_remove_devices(i);
	class_destroy(sbpipe_class);
err_region:
	unregister_chrdev_region(base_dev, SBPIPE_MINORS);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	sbpipe_remove_devices(SBPIPE_MINORS);
	class_destroy(sbpipe_class);
	unregister_chrdev_region(base_dev, SBPIPE_MINORS);
	pr_info("sbpipe: unloaded\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Two independent blocking FIFO character devices");
