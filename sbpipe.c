// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe: character device kieu pipe, phat trien tu simplebuf.
 * Build voi -DBUG_NO_LOCK de tao ban loi (bo lock) cho phan kiem thu.
 */
#include <linux/module.h>
#include <linux/version.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/delay.h>

#define DEVICE_NAME	"sbpipe"
#define NR_DEVS		2
#define ATOMIC_WRITE	64
#define MAX_CAPACITY	(1U << 20)

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Ring buffer size in bytes (64..1048576)");

/*
 * Bat bien (khi giu lock): 0 <= count <= capacity, 0 <= head < capacity.
 * head: vi tri byte cu nhat. Byte moi ghi vao (head + count) % capacity.
 */
struct sbpipe_dev {
	struct cdev cdev;
	struct mutex lock;		/* bao ve data, head, count, nwriters */
	wait_queue_head_t readq;	/* reader cho co du lieu */
	wait_queue_head_t writeq;	/* writer cho co cho trong */
	char *data;
	size_t head;
	size_t count;
	unsigned int nwriters;
};

static struct sbpipe_dev devs[NR_DEVS];
static dev_t base_devt;
static struct class *sbclass;

#ifdef BUG_NO_LOCK
static int sb_lock_intr(struct sbpipe_dev *d) { return 0; }
static void sb_lock(struct sbpipe_dev *d) { }
static void sb_unlock(struct sbpipe_dev *d) { }
static void sb_race_window(void) { usleep_range(10, 50); }
#else
static int sb_lock_intr(struct sbpipe_dev *d)
{
	return mutex_lock_interruptible(&d->lock) ? -ERESTARTSYS : 0;
}
static void sb_lock(struct sbpipe_dev *d) { mutex_lock(&d->lock); }
static void sb_unlock(struct sbpipe_dev *d) { mutex_unlock(&d->lock); }
static void sb_race_window(void) { }
#endif

static size_t sb_space(struct sbpipe_dev *d)
{
	return capacity - READ_ONCE(d->count);
}

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *d = container_of(inode->i_cdev,
					    struct sbpipe_dev, cdev);

	filp->private_data = d;
	if (filp->f_mode & FMODE_WRITE) {
		sb_lock(d);
		d->nwriters++;
		sb_unlock(d);
	}
	/* stream: khong co vi tri file, lseek tra ve -ESPIPE */
	return stream_open(inode, filp);
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *d = filp->private_data;
	bool last = false;

	if (filp->f_mode & FMODE_WRITE) {
		sb_lock(d);
		last = (--d->nwriters == 0);
		sb_unlock(d);
	}
	/* writer cuoi cung dong: danh thuc reader de nhan EOF */
	if (last)
		wake_up_interruptible(&d->readq);
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *buf,
			   size_t len, loff_t *ppos)
{
	struct sbpipe_dev *d = filp->private_data;
	size_t n, first;
	int ret;

	if (len == 0)
		return 0;

	ret = sb_lock_intr(d);
	if (ret)
		return ret;

	while (d->count == 0) {
		if (d->nwriters == 0) {
			sb_unlock(d);
			return 0;	/* EOF */
		}
		sb_unlock(d);		/* nha lock truoc khi ngu */

		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(d->readq,
					     READ_ONCE(d->count) > 0 ||
					     READ_ONCE(d->nwriters) == 0))
			return -ERESTARTSYS;

		ret = sb_lock_intr(d);	/* lay lai lock, kiem tra lai */
		if (ret)
			return ret;
	}

	n = min3(len, d->count, (size_t)capacity);
	first = min(n, (size_t)capacity - d->head);

	/* chi xoa du lieu sau khi copy thanh cong toan bo */
	if (copy_to_user(buf, d->data + d->head, first) ||
	    copy_to_user(buf + first, d->data, n - first)) {
		sb_unlock(d);
		return -EFAULT;
	}
	sb_race_window();
	d->head = (d->head + n) % capacity;
	WRITE_ONCE(d->count, d->count - n);
	sb_unlock(d);

	wake_up_interruptible(&d->writeq);
	return n;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *buf,
			    size_t len, loff_t *ppos)
{
	struct sbpipe_dev *d = filp->private_data;
	size_t n, need, tail, first;
	char *tmp;
	ssize_t ret;

	if (len == 0)
		return 0;

	/*
	 * Copy tu user vao bo dem tam truoc khi lay lock: neu con tro loi
	 * thi ring buffer khong bi thay doi.
	 */
	n = min(len, (size_t)capacity);
	tmp = kvmalloc(n, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	if (copy_from_user(tmp, buf, n)) {
		ret = -EFAULT;
		goto out_free;
	}

	/* write <= 64 byte phai vao tron mot lan */
	need = len <= ATOMIC_WRITE ? len : 1;

	ret = sb_lock_intr(d);
	if (ret)
		goto out_free;

	while (sb_space(d) < need) {
		sb_unlock(d);
		if (filp->f_flags & O_NONBLOCK) {
			ret = -EAGAIN;
			goto out_free;
		}
		if (wait_event_interruptible(d->writeq, sb_space(d) >= need)) {
			ret = -ERESTARTSYS;
			goto out_free;
		}
		ret = sb_lock_intr(d);
		if (ret)
			goto out_free;
	}

	n = min(n, sb_space(d));
	tail = (d->head + d->count) % capacity;
	first = min(n, (size_t)capacity - tail);
	memcpy(d->data + tail, tmp, first);
	memcpy(d->data, tmp + first, n - first);
	sb_race_window();
	WRITE_ONCE(d->count, d->count + n);
	sb_unlock(d);

	wake_up_interruptible(&d->readq);
	ret = n;
out_free:
	kvfree(tmp);
	return ret;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_dev *d = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &d->readq, wait);
	poll_wait(filp, &d->writeq, wait);

	sb_lock(d);
	if (d->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	if (sb_space(d) > 0)
		mask |= EPOLLOUT | EPOLLWRNORM;
	sb_unlock(d);

	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner   = THIS_MODULE,	/* rmmod bi tu choi khi con file mo */
	.open    = sbpipe_open,
	.release = sbpipe_release,
	.read    = sbpipe_read,
	.write   = sbpipe_write,
	.poll    = sbpipe_poll,
};

static int sbpipe_setup(int i)
{
	struct sbpipe_dev *d = &devs[i];
	dev_t devt = MKDEV(MAJOR(base_devt), i);
	struct device *dev;
	int ret;

	mutex_init(&d->lock);
	init_waitqueue_head(&d->readq);
	init_waitqueue_head(&d->writeq);

	d->data = kvmalloc(capacity, GFP_KERNEL);
	if (!d->data)
		return -ENOMEM;

	cdev_init(&d->cdev, &sbpipe_fops);
	d->cdev.owner = THIS_MODULE;
	ret = cdev_add(&d->cdev, devt, 1);
	if (ret)
		goto err_free;

	dev = device_create(sbclass, NULL, devt, NULL, DEVICE_NAME "%d", i);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_cdev;
	}
	return 0;

err_cdev:
	cdev_del(&d->cdev);
err_free:
	kvfree(d->data);
	return ret;
}

static void sbpipe_teardown(int i)
{
	device_destroy(sbclass, MKDEV(MAJOR(base_devt), i));
	cdev_del(&devs[i].cdev);
	kvfree(devs[i].data);
}

static int __init sbpipe_init(void)
{
	int ret, i;

	if (capacity < ATOMIC_WRITE || capacity > MAX_CAPACITY)
		return -EINVAL;

	ret = alloc_chrdev_region(&base_devt, 0, NR_DEVS, DEVICE_NAME);
	if (ret)
		return ret;

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 4, 0)
	sbclass = class_create(THIS_MODULE, DEVICE_NAME);
#else
	sbclass = class_create(DEVICE_NAME);
#endif
	if (IS_ERR(sbclass)) {
		ret = PTR_ERR(sbclass);
		goto err_region;
	}

	for (i = 0; i < NR_DEVS; i++) {
		ret = sbpipe_setup(i);
		if (ret)
			goto err_devs;
	}

	pr_info("sbpipe: loaded, major=%u, capacity=%u\n",
		MAJOR(base_devt), capacity);
	return 0;

err_devs:
	while (--i >= 0)
		sbpipe_teardown(i);
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(base_devt, NR_DEVS);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i;

	for (i = 0; i < NR_DEVS; i++)
		sbpipe_teardown(i);
	class_destroy(sbclass);
	unregister_chrdev_region(base_devt, NR_DEVS);
	pr_info("sbpipe: unloaded\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Pipe-like character driver built from simplebuf");
