// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos Shannon 5123 CP bootloader SPI transport for Galaxy Note20 Ultra (c2s).
 *
 * Boot-inert by design: probe() configures the SPI device and registers a
 * root-only /dev/cpboot_spi character device without performing any SPI bus
 * transfers at boot. Loading the CP BOOT stage uses a single contiguous
 * spi_sync() transfer so chip-select remains asserted for the entire image.
 */

#include <linux/capability.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sizes.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define EXYNOS_CPBOOT_SPI_MAX_SIZE	SZ_128K

struct exynos_cpboot_spi {
	struct spi_device *spi;
	struct miscdevice misc;
	struct mutex lock;
	size_t loaded_bytes;
	int last_ret;
};

static int exynos_cpboot_spi_open(struct inode *inode, struct file *filp)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return 0;
}

static ssize_t exynos_cpboot_spi_write(struct file *filp,
				       const char __user *ubuf,
				       size_t count, loff_t *ppos)
{
	struct exynos_cpboot_spi *ctx = container_of(filp->private_data,
						     struct exynos_cpboot_spi,
						     misc);
	struct spi_transfer xfer = { };
	struct spi_message msg;
	void *buf;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (count == 0 || count > EXYNOS_CPBOOT_SPI_MAX_SIZE)
		return -EINVAL;

	buf = vzalloc(count);
	if (!buf)
		return -ENOMEM;

	if (copy_from_user(buf, ubuf, count)) {
		vfree(buf);
		return -EFAULT;
	}

	mutex_lock(&ctx->lock);
	xfer.tx_buf = buf;
	xfer.len = count;
	xfer.bits_per_word = 8;
	xfer.speed_hz = ctx->spi->max_speed_hz;

	spi_message_init(&msg);
	spi_message_add_tail(&xfer, &msg);
	ret = spi_sync(ctx->spi, &msg);

	ctx->loaded_bytes = ret ? 0 : count;
	ctx->last_ret = ret;
	dev_info(&ctx->spi->dev,
		 "sent %zu-byte CP boot image via SPI%d (ret=%d)\n",
		 count, ctx->spi->controller->bus_num, ret);
	mutex_unlock(&ctx->lock);

	vfree(buf);
	return ret ? ret : count;
}

static const struct file_operations exynos_cpboot_spi_fops = {
	.owner = THIS_MODULE,
	.open = exynos_cpboot_spi_open,
	.write = exynos_cpboot_spi_write,
	.llseek = noop_llseek,
};

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	size_t loaded_bytes;
	int last_ret;

	mutex_lock(&ctx->lock);
	loaded_bytes = ctx->loaded_bytes;
	last_ret = ctx->last_ret;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "loaded_bytes=%zu last_ret=%d max_hz=%u\n",
			 loaded_bytes, last_ret, ctx->spi->max_speed_hz);
}

static DEVICE_ATTR_RO(status);

static struct attribute *exynos_cpboot_spi_attrs[] = {
	&dev_attr_status.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos_cpboot_spi);

static int exynos_cpboot_spi_probe(struct spi_device *spi)
{
	struct exynos_cpboot_spi *ctx;
	int ret;

	ctx = devm_kzalloc(&spi->dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	spi->bits_per_word = 8;
	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "spi_setup failed\n");

	ctx->spi = spi;
	mutex_init(&ctx->lock);
	ctx->misc.minor = MISC_DYNAMIC_MINOR;
	ctx->misc.name = "cpboot_spi";
	ctx->misc.fops = &exynos_cpboot_spi_fops;
	ctx->misc.mode = 0600;
	ctx->misc.parent = &spi->dev;

	spi_set_drvdata(spi, ctx);

	ret = misc_register(&ctx->misc);
	if (ret)
		return dev_err_probe(&spi->dev, ret,
				     "failed to register /dev/cpboot_spi\n");

	dev_info(&spi->dev,
		 "bound (stage 0 inert): bus=%d cs=%u max_hz=%u /dev/cpboot_spi\n",
		 spi->controller->bus_num, spi_get_chipselect(spi, 0),
		 spi->max_speed_hz);

	return 0;
}

static void exynos_cpboot_spi_remove(struct spi_device *spi)
{
	struct exynos_cpboot_spi *ctx = spi_get_drvdata(spi);

	misc_deregister(&ctx->misc);
}

static const struct of_device_id exynos_cpboot_spi_of_match[] = {
	{ .compatible = "samsung,exynos-cp-spi" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos_cpboot_spi_of_match);

static struct spi_driver exynos_cpboot_spi_driver = {
	.driver = {
		.name = "exynos-cpboot-spi",
		.of_match_table = exynos_cpboot_spi_of_match,
		.dev_groups = exynos_cpboot_spi_groups,
	},
	.probe = exynos_cpboot_spi_probe,
	.remove = exynos_cpboot_spi_remove,
};
module_spi_driver(exynos_cpboot_spi_driver);

MODULE_DESCRIPTION("Exynos Shannon 5123 CP bootloader SPI transport");
MODULE_LICENSE("GPL");
