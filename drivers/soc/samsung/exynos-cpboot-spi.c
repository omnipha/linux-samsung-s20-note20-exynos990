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
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/sizes.h>
#include <linux/spi/spi.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define EXYNOS_CPBOOT_SPI_MAX_SIZE	SZ_128K
#define EXYNOS_CPBOOT_RX_SAMPLE_LEN	64
/* 26 MHz oscclk / 3 = 8.67 MHz; with spi-s3c64xx clk_div=4 -> ~2.17 MHz SCK */
#define EXYNOS_CPBOOT_SPI_SRC_HZ	8666667UL

struct exynos_cpboot_spi {
	struct spi_device *spi;
	struct miscdevice misc;
	struct mutex lock;
	size_t loaded_bytes;
	int last_ret;
	bool clk_2m15;
	bool rx_capture;
	bool loopback;
	bool miso_pull;
	bool hw_cs;
	size_t rx_bytes;
	size_t rx_nonzero;
	size_t rx_ff;
	ssize_t rx_first_nz;
	size_t rx_head_len;
	size_t rx_nz_len;
	size_t rx_nz_off;
	size_t rx_tail_len;
	u8 rx_head[EXYNOS_CPBOOT_RX_SAMPLE_LEN];
	u8 rx_nz[EXYNOS_CPBOOT_RX_SAMPLE_LEN];
	u8 rx_tail[EXYNOS_CPBOOT_RX_SAMPLE_LEN];
};

static int exynos_cpboot_spi_apply_2m15_clk(struct exynos_cpboot_spi *ctx)
{
	struct device *ctrl_dev = ctx->spi->controller->dev.parent;
	struct device_node *cmu_np;
	struct clk *ipclk, *div_clk, *mux_clk, *osc_clk;
	struct clk *old_parent, *new_parent;
	unsigned long old_div_rate;
	int ret;

	if (!ctrl_dev)
		return -ENODEV;

	ipclk = clk_get(ctrl_dev, "spi_busclk0");
	if (IS_ERR(ipclk)) {
		ret = PTR_ERR(ipclk);
		dev_err(&ctx->spi->dev, "failed to get spi_busclk0: %d\n", ret);
		return ret;
	}

	div_clk = clk_get_parent(ipclk);
	mux_clk = clk_get_parent(div_clk);
	if (!div_clk || !mux_clk) {
		dev_err(&ctx->spi->dev,
			"missing USI16 clock parent chain (div=%p mux=%p)\n",
			div_clk, mux_clk);
		clk_put(ipclk);
		return -ENODEV;
	}

	cmu_np = of_find_compatible_node(NULL, NULL,
					 "samsung,exynos990-cmu-peric1");
	if (!cmu_np) {
		dev_err(&ctx->spi->dev, "cmu_peric1 DT node not found\n");
		clk_put(ipclk);
		return -ENODEV;
	}

	osc_clk = of_clk_get_by_name(cmu_np, "oscclk");
	of_node_put(cmu_np);
	if (IS_ERR(osc_clk)) {
		ret = PTR_ERR(osc_clk);
		dev_err(&ctx->spi->dev, "failed to get oscclk: %d\n", ret);
		clk_put(ipclk);
		return ret;
	}

	old_parent = clk_get_parent(mux_clk);
	old_div_rate = clk_get_rate(div_clk);
	dev_info(&ctx->spi->dev,
		 "clk_2m15 before: mux_osc=%d mux_rate=%lu div_rate=%lu ipclk_rate=%lu\n",
		 old_parent ? clk_is_match(old_parent, osc_clk) : 0,
		 clk_get_rate(mux_clk), old_div_rate, clk_get_rate(ipclk));

	ret = clk_set_parent(mux_clk, osc_clk);
	if (ret) {
		dev_err(&ctx->spi->dev, "clk_set_parent(oscclk) failed: %d\n",
			ret);
		goto out_put;
	}

	ret = clk_set_rate(div_clk, EXYNOS_CPBOOT_SPI_SRC_HZ);
	if (ret) {
		dev_err(&ctx->spi->dev, "clk_set_rate(%lu) failed: %d\n",
			EXYNOS_CPBOOT_SPI_SRC_HZ, ret);
		goto out_put;
	}

	new_parent = clk_get_parent(mux_clk);
	dev_info(&ctx->spi->dev,
		 "clk_2m15 after: mux_osc=%d mux_rate=%lu div_rate=%lu ipclk_rate=%lu\n",
		 new_parent ? clk_is_match(new_parent, osc_clk) : 0,
		 clk_get_rate(mux_clk), clk_get_rate(div_clk),
		 clk_get_rate(ipclk));

out_put:
	clk_put(osc_clk);
	clk_put(ipclk);
	return ret;
}

static int exynos_cpboot_spi_open(struct inode *inode, struct file *filp)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return 0;
}

static void exynos_cpboot_spi_record_rx(struct exynos_cpboot_spi *ctx,
					const u8 *rx_buf, size_t count)
{
	size_t i;
	size_t nz = 0, ff = 0;
	ssize_t first_nz = -1;

	for (i = 0; i < count; i++) {
		if (rx_buf[i] != 0x00) {
			nz++;
			if (first_nz < 0)
				first_nz = i;
			if (rx_buf[i] == 0xff)
				ff++;
		}
	}

	ctx->rx_bytes = count;
	ctx->rx_nonzero = nz;
	ctx->rx_ff = ff;
	ctx->rx_first_nz = first_nz;

	ctx->rx_head_len = min_t(size_t, count, EXYNOS_CPBOOT_RX_SAMPLE_LEN);
	memcpy(ctx->rx_head, rx_buf, ctx->rx_head_len);

	if (first_nz >= 0) {
		ctx->rx_nz_off = (size_t)first_nz;
		ctx->rx_nz_len = min_t(size_t, count - ctx->rx_nz_off,
				       EXYNOS_CPBOOT_RX_SAMPLE_LEN);
		memcpy(ctx->rx_nz, rx_buf + ctx->rx_nz_off, ctx->rx_nz_len);
	} else {
		ctx->rx_nz_off = 0;
		ctx->rx_nz_len = 0;
	}

	ctx->rx_tail_len = min_t(size_t, count, EXYNOS_CPBOOT_RX_SAMPLE_LEN);
	memcpy(ctx->rx_tail, rx_buf + count - ctx->rx_tail_len,
	       ctx->rx_tail_len);
}

static void exynos_cpboot_spi_clear_rx(struct exynos_cpboot_spi *ctx)
{
	ctx->rx_bytes = 0;
	ctx->rx_nonzero = 0;
	ctx->rx_ff = 0;
	ctx->rx_first_nz = -1;
	ctx->rx_head_len = 0;
	ctx->rx_nz_len = 0;
	ctx->rx_nz_off = 0;
	ctx->rx_tail_len = 0;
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
	u8 *rx_buf = NULL;
	bool capture_rx;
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
	capture_rx = ctx->rx_capture;
	if (capture_rx) {
		rx_buf = vzalloc(count);
		if (!rx_buf) {
			mutex_unlock(&ctx->lock);
			vfree(buf);
			return -ENOMEM;
		}
	}

	if (ctx->clk_2m15) {
		ret = exynos_cpboot_spi_apply_2m15_clk(ctx);
		if (ret) {
			ctx->loaded_bytes = 0;
			ctx->last_ret = ret;
			exynos_cpboot_spi_clear_rx(ctx);
			mutex_unlock(&ctx->lock);
			vfree(rx_buf);
			vfree(buf);
			return ret;
		}
	}

	if (ctx->loopback)
		ctx->spi->mode |= SPI_LOOP;
	else
		ctx->spi->mode &= ~SPI_LOOP;

	xfer.tx_buf = buf;
	xfer.rx_buf = rx_buf;
	xfer.len = count;
	xfer.bits_per_word = 8;
	xfer.speed_hz = ctx->spi->max_speed_hz;

	spi_message_init(&msg);
	spi_message_add_tail(&xfer, &msg);
	ret = spi_sync(ctx->spi, &msg);

	ctx->loaded_bytes = ret ? 0 : count;
	ctx->last_ret = ret;
	if (rx_buf && !ret)
		exynos_cpboot_spi_record_rx(ctx, rx_buf, count);
	else
		exynos_cpboot_spi_clear_rx(ctx);

	dev_info(&ctx->spi->dev,
		 "sent %zu-byte CP boot image via SPI%d (ret=%d rx=%d loop=%d nz=%zu ff=%zu first_nz=%zd)\n",
		 count, ctx->spi->controller->bus_num, ret,
		 rx_buf ? 1 : 0, ctx->loopback ? 1 : 0,
		 ctx->rx_nonzero, ctx->rx_ff, ctx->rx_first_nz);
	mutex_unlock(&ctx->lock);

	vfree(rx_buf);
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
	size_t loaded_bytes, rx_bytes, rx_nonzero, rx_ff;
	ssize_t rx_first_nz;
	int last_ret;
	bool clk_2m15, rx_capture, loopback, miso_pull, hw_cs;

	mutex_lock(&ctx->lock);
	loaded_bytes = ctx->loaded_bytes;
	last_ret = ctx->last_ret;
	clk_2m15 = ctx->clk_2m15;
	rx_capture = ctx->rx_capture;
	loopback = ctx->loopback;
	miso_pull = ctx->miso_pull;
	hw_cs = ctx->hw_cs;
	rx_bytes = ctx->rx_bytes;
	rx_nonzero = ctx->rx_nonzero;
	rx_ff = ctx->rx_ff;
	rx_first_nz = ctx->rx_first_nz;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf,
			 "loaded_bytes=%zu last_ret=%d max_hz=%u clk_2m15=%u rx_capture=%u loopback=%u miso_pull=%u hw_cs=%u rx_bytes=%zu rx_nonzero=%zu rx_ff=%zu first_nz=%zd\n",
			 loaded_bytes, last_ret, ctx->spi->max_speed_hz,
			 clk_2m15 ? 1U : 0U, rx_capture ? 1U : 0U,
			 loopback ? 1U : 0U, miso_pull ? 1U : 0U,
			 hw_cs ? 1U : 0U,
			 rx_bytes, rx_nonzero, rx_ff, rx_first_nz);
}

static DEVICE_ATTR_RO(status);

static ssize_t rx_capture_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	bool rx_capture;

	mutex_lock(&ctx->lock);
	rx_capture = ctx->rx_capture;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "%u\n", rx_capture ? 1U : 0U);
}

static ssize_t rx_capture_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctx->lock);
	ctx->rx_capture = !!val;
	mutex_unlock(&ctx->lock);

	dev_info(dev, "rx_capture=%u\n", val);
	return count;
}

static DEVICE_ATTR(rx_capture, 0600, rx_capture_show, rx_capture_store);

static int exynos_cpboot_spi_emit_hex(char *buf, int len, const char *label,
				      size_t off, const u8 *data,
				      size_t data_len)
{
	size_t i;

	len += sysfs_emit_at(buf, len, "%s@0x%zx[%zu]:", label, off, data_len);
	for (i = 0; i < data_len; i++)
		len += sysfs_emit_at(buf, len, " %02x", data[i]);
	len += sysfs_emit_at(buf, len, "\n");
	return len;
}

static ssize_t rx_dump_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	int len = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctx->lock);
	len += sysfs_emit_at(buf, len,
			     "rx_bytes=%zu rx_nonzero=%zu rx_ff=%zu first_nz=%zd\n",
			     ctx->rx_bytes, ctx->rx_nonzero, ctx->rx_ff,
			     ctx->rx_first_nz);
	if (ctx->rx_head_len)
		len = exynos_cpboot_spi_emit_hex(buf, len, "head", 0,
						 ctx->rx_head,
						 ctx->rx_head_len);
	if (ctx->rx_nz_len)
		len = exynos_cpboot_spi_emit_hex(buf, len, "first_nz",
						 ctx->rx_nz_off,
						 ctx->rx_nz, ctx->rx_nz_len);
	if (ctx->rx_tail_len && ctx->rx_bytes > ctx->rx_head_len)
		len = exynos_cpboot_spi_emit_hex(buf, len, "tail",
						 ctx->rx_bytes - ctx->rx_tail_len,
						 ctx->rx_tail,
						 ctx->rx_tail_len);
	mutex_unlock(&ctx->lock);

	return len;
}

static DEVICE_ATTR(rx_dump, 0400, rx_dump_show, NULL);

static ssize_t clk_2m15_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	bool clk_2m15;

	mutex_lock(&ctx->lock);
	clk_2m15 = ctx->clk_2m15;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "%u\n", clk_2m15 ? 1U : 0U);
}

static ssize_t clk_2m15_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctx->lock);
	ctx->clk_2m15 = !!val;
	mutex_unlock(&ctx->lock);

	dev_info(dev, "clk_2m15=%u\n", val);
	return count;
}

static DEVICE_ATTR(clk_2m15, 0600, clk_2m15_show, clk_2m15_store);

static ssize_t loopback_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	bool loopback;

	mutex_lock(&ctx->lock);
	loopback = ctx->loopback;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "%u\n", loopback ? 1U : 0U);
}

static ssize_t loopback_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;
	if (val && !(ctx->spi->controller->mode_bits & SPI_LOOP))
		return -EOPNOTSUPP;

	mutex_lock(&ctx->lock);
	ctx->loopback = !!val;
	mutex_unlock(&ctx->lock);

	dev_info(dev, "loopback=%u\n", val);
	return count;
}

static DEVICE_ATTR(loopback, 0600, loopback_show, loopback_store);

static int exynos_cpboot_spi_select_pinctrl(struct exynos_cpboot_spi *ctx,
					    const char *state_name)
{
	struct device *ctrl_dev = ctx->spi->controller->dev.parent;
	struct pinctrl *p;
	struct pinctrl_state *state;
	int ret;

	if (!ctrl_dev)
		return -ENODEV;

	p = pinctrl_get(ctrl_dev);
	if (IS_ERR(p))
		return PTR_ERR(p);

	state = pinctrl_lookup_state(p, state_name);
	if (IS_ERR(state)) {
		ret = PTR_ERR(state);
		pinctrl_put(p);
		return ret;
	}

	ret = pinctrl_select_state(p, state);
	pinctrl_put(p);
	return ret;
}

static ssize_t exynos_cpboot_spi_pinctrl_store(struct device *dev,
					       const char *buf, size_t count,
					       const char *active_state,
					       bool *flag, bool *other_flag,
					       const char *name)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctx->lock);
	ret = exynos_cpboot_spi_select_pinctrl(ctx,
					       val ? active_state : PINCTRL_STATE_DEFAULT);
	if (!ret) {
		*flag = !!val;
		if (val && other_flag)
			*other_flag = false;
	}
	mutex_unlock(&ctx->lock);

	if (ret)
		return ret;

	dev_info(dev, "%s=%u\n", name, val);
	return count;
}

static ssize_t miso_pull_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	bool miso_pull;

	mutex_lock(&ctx->lock);
	miso_pull = ctx->miso_pull;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "%u\n", miso_pull ? 1U : 0U);
}

static ssize_t miso_pull_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);

	return exynos_cpboot_spi_pinctrl_store(dev, buf, count, "miso_pu",
						 &ctx->miso_pull, &ctx->hw_cs,
						 "miso_pull");
}

static DEVICE_ATTR(miso_pull, 0600, miso_pull_show, miso_pull_store);

static ssize_t hw_cs_show(struct device *dev,
			  struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);
	bool hw_cs;

	mutex_lock(&ctx->lock);
	hw_cs = ctx->hw_cs;
	mutex_unlock(&ctx->lock);

	return sysfs_emit(buf, "%u\n", hw_cs ? 1U : 0U);
}

static ssize_t hw_cs_store(struct device *dev,
			   struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct exynos_cpboot_spi *ctx = dev_get_drvdata(dev);

	return exynos_cpboot_spi_pinctrl_store(dev, buf, count, "hw_cs",
						 &ctx->hw_cs, &ctx->miso_pull,
						 "hw_cs");
}

static DEVICE_ATTR(hw_cs, 0600, hw_cs_show, hw_cs_store);

static struct attribute *exynos_cpboot_spi_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_clk_2m15.attr,
	&dev_attr_rx_capture.attr,
	&dev_attr_rx_dump.attr,
	&dev_attr_loopback.attr,
	&dev_attr_miso_pull.attr,
	&dev_attr_hw_cs.attr,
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
	ctx->rx_first_nz = -1;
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
