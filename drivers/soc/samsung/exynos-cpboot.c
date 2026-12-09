// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos Shannon 5123 CP boot GPIO controller for Galaxy Note20 Ultra (c2s).
 *
 * Boot-inert by design: probe() acquires all CP control/status GPIOs with
 * GPIOD_ASIS and performs no pin direction or level changes at boot. Power
 * sequencing is triggered exclusively post-boot via sysfs opt-in.
 */

#include <linux/arm-smccc.h>
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_reserved_mem.h>
#include <linux/pci.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

/* Exynos990 EL2 S2MPU HVC constants for HSI2 (PCIe2 modem), matching stock exynos-s2mpu. */
#define EXYNOS_HVC_SET_S2MPU		0xc6000100UL
#define EXYNOS_S2MPU_MODEM_VID		0UL
#define EXYNOS_S2MPU_HSI2_INDEX		25UL
#define EXYNOS_S2MPU_HSI2_ARG1		((EXYNOS_S2MPU_MODEM_VID << 16) | \
					 EXYNOS_S2MPU_HSI2_INDEX)
#define EXYNOS_S2MPU_NO_ACCESS		0UL
#define EXYNOS_S2MPU_READ_WRITE		3UL

enum cpboot_gpio_id {
	CPBOOT_CP_PWR_ON = 0,
	CPBOOT_NRESET_N,
	CPBOOT_PDA_ACTIVE,
	CPBOOT_AP2CP_WAKE,
	CPBOOT_CP_PS_HOLD,
	CPBOOT_PHONE_ACTIVE,
	CPBOOT_CP2AP_WAKE,
	CPBOOT_NUM_GPIOS,
};

static const char * const cpboot_gpio_names[CPBOOT_NUM_GPIOS] = {
	[CPBOOT_CP_PWR_ON]    = "cp-pwr-on",
	[CPBOOT_NRESET_N]     = "nreset-n",
	[CPBOOT_PDA_ACTIVE]   = "pda-active",
	[CPBOOT_AP2CP_WAKE]   = "ap2cp-wake",
	[CPBOOT_CP_PS_HOLD]   = "cp-ps-hold",
	[CPBOOT_PHONE_ACTIVE] = "phone-active",
	[CPBOOT_CP2AP_WAKE]   = "cp2ap-wake",
};

enum cpboot_rmem_id {
	CPBOOT_RMEM_SHMEM = 0,
	CPBOOT_RMEM_PKTPROC,
	CPBOOT_NUM_RMEM,
};

static const char * const cpboot_rmem_names[CPBOOT_NUM_RMEM] = {
	[CPBOOT_RMEM_SHMEM]   = "cpboot_shmem",
	[CPBOOT_RMEM_PKTPROC] = "cpboot_pktproc",
};

struct exynos_cpboot_ctrl;

struct cpboot_rmem_dev {
	struct exynos_cpboot_ctrl *ctrl;
	struct miscdevice misc;
	struct resource res;
	bool res_valid;
	void __iomem *base;
	unsigned int open_cnt;
};

struct exynos_cpboot_ctrl {
	struct device *dev;
	struct gpio_desc *gpios[CPBOOT_NUM_GPIOS];
	struct pinctrl *pinctrl;
	struct pinctrl_state *pinctrl_active;
	struct mutex lock;
	unsigned int power_state;
	bool pinctrl_selected;
	bool s2mpu_granted;
	struct cpboot_rmem_dev rmem[CPBOOT_NUM_RMEM];
};

static bool cpboot_pci_optin;

static void cpboot_read_vals(struct exynos_cpboot_ctrl *ctrl,
			     int vals[CPBOOT_NUM_GPIOS])
{
	int i;

	for (i = 0; i < CPBOOT_NUM_GPIOS; i++)
		vals[i] = gpiod_get_value_cansleep(ctrl->gpios[i]);
}

static void cpboot_poll_cp2ap(struct exynos_cpboot_ctrl *ctrl)
{
	int ps_hold = 0, phone_active = 0, cp2ap_wake = 0;
	bool ps_hold_logged = false;
	int i;

	for (i = 0; i < 50; i++) {
		ps_hold = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]);
		phone_active = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PHONE_ACTIVE]);
		cp2ap_wake = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP2AP_WAKE]);
		if (ps_hold > 0 && !ps_hold_logged) {
			dev_info(ctrl->dev,
				 "cp_ps_hold asserted high at +%d ms (phone_active=%d cp2ap_wake=%d)\n",
				 (i + 1) * 10, phone_active, cp2ap_wake);
			ps_hold_logged = true;
		}
		msleep(10);
	}

	dev_info(ctrl->dev,
		 "post-sequence CP2AP lines at +500 ms: cp_ps_hold=%d phone_active=%d cp2ap_wake=%d\n",
		 ps_hold, phone_active, cp2ap_wake);
}

static int cpboot_power_off(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		return ret;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_CP_PWR_ON], 0);
	if (ret)
		return ret;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_PDA_ACTIVE], 0);
	if (ret)
		return ret;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], 0);
	if (ret)
		return ret;

	ctrl->power_state = 0;
	dev_info(ctrl->dev, "CP powered off (nreset_n=0 cp_pwr_on=0 pda_active=0)\n");
	return 0;
}

static int cpboot_ensure_active_pinctrl(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	if (ctrl->pinctrl_selected)
		return 0;

	ret = pinctrl_select_state(ctrl->pinctrl, ctrl->pinctrl_active);
	if (ret) {
		dev_err(ctrl->dev, "failed to select active pinctrl: %d\n", ret);
		return ret;
	}

	ctrl->pinctrl_selected = true;
	dev_info(ctrl->dev, "active pinctrl selected (cp_ps_hold=%d)\n",
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]));
	return 0;
}

static int cpboot_power_on(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	ret = cpboot_ensure_active_pinctrl(ctrl);
	if (ret)
		return ret;

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_PDA_ACTIVE], 1);
	if (ret)
		return ret;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], 0);
	if (ret)
		return ret;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		return ret;

	msleep(10);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_CP_PWR_ON], 1);
	if (ret)
		return ret;

	msleep(50);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 1);
	if (ret)
		return ret;

	ctrl->power_state = 1;
	dev_info(ctrl->dev, "CP power-on sequence applied (cp_pwr_on=1 nreset_n=1 pda_active=1)\n");
	cpboot_poll_cp2ap(ctrl);
	return 0;
}

static int cpboot_reset_pulse(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		return ret;
	msleep(20);
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 1);
	if (ret)
		return ret;

	dev_info(ctrl->dev, "CP nreset_n pulse applied\n");
	cpboot_poll_cp2ap(ctrl);
	return 0;
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	int vals[CPBOOT_NUM_GPIOS];

	mutex_lock(&ctrl->lock);
	cpboot_read_vals(ctrl, vals);
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf,
			 "power_state=%u cp_pwr_on=%d nreset_n=%d pda_active=%d ap2cp_wake=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d\n",
			 ctrl->power_state,
			 vals[CPBOOT_CP_PWR_ON], vals[CPBOOT_NRESET_N],
			 vals[CPBOOT_PDA_ACTIVE], vals[CPBOOT_AP2CP_WAKE],
			 vals[CPBOOT_CP_PS_HOLD], vals[CPBOOT_PHONE_ACTIVE],
			 vals[CPBOOT_CP2AP_WAKE]);
}

static ssize_t cp_power_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;

	mutex_lock(&ctrl->lock);
	val = ctrl->power_state;
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t cp_power_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int cmd;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &cmd);
	if (ret)
		return ret;

	mutex_lock(&ctrl->lock);
	switch (cmd) {
	case 0:
		ret = cpboot_power_off(ctrl);
		break;
	case 1:
		ret = cpboot_power_on(ctrl);
		break;
	case 2:
		ret = cpboot_reset_pulse(ctrl);
		break;
	default:
		ret = -EINVAL;
		break;
	}
	mutex_unlock(&ctrl->lock);

	return ret ? ret : count;
}

static ssize_t ap2cp_wake_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	int val;

	mutex_lock(&ctrl->lock);
	val = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_AP2CP_WAKE]);
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t ap2cp_wake_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (!ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	ret = cpboot_ensure_active_pinctrl(ctrl);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], val);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	dev_info(ctrl->dev,
		 "ap2cp_wake=%u applied (cp_ps_hold=%d phone_active=%d cp2ap_wake=%d)\n",
		 val,
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]),
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PHONE_ACTIVE]),
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP2AP_WAKE]));
	if (val)
		cpboot_poll_cp2ap(ctrl);
	mutex_unlock(&ctrl->lock);

	return count;
}

static int cpboot_get_cp_rmem(struct device *dev, struct resource *res)
{
	int ret;

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0, res);
	if (ret)
		return ret;
	if (!resource_size(res))
		return -EINVAL;
	return 0;
}

static void cpboot_zero_io(void __iomem *base, size_t off, size_t len)
{
	size_t i;

	for (i = 0; i < len; i += 4)
		writel(0, base + off + i);
}

static ssize_t shmem_dump_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource res;
	void __iomem *base;
	void __iomem *rx_base = NULL;
	const size_t dump_size = 0x4000;
	const size_t scan_size = 0x1000;
	size_t i, nz_all = 0, nz_srinfo = 0;
	ssize_t first_nz = -1;
	int len = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = cpboot_get_cp_rmem(dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < dump_size)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	base = ioremap_wc(res.start, dump_size);
	if (!base) {
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}
	if (resource_size(&res) >= 0x200040)
		rx_base = ioremap_wc(res.start + 0x200000, 0x40);

	for (i = 0; i < scan_size; i += 4) {
		u32 v = readl(base + i);

		if (v) {
			nz_all++;
			if (first_nz < 0)
				first_nz = i;
			if (i >= 0x28 && i < 0x400)
				nz_srinfo++;
		}
	}

	len += sysfs_emit_at(buf, len,
			     "base=%pa size=%#zx nz_words=%zu/%zu srinfo_nz=%zu first_nz=%zd\n",
			     &res.start, (size_t)resource_size(&res),
			     nz_all, scan_size / 4, nz_srinfo, first_nz);

	len += sysfs_emit_at(buf, len, "hdr[00..24]:");
	for (i = 0x00; i <= 0x24; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "srinfo[28..64]:");
	for (i = 0x28; i <= 0x64; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "mbox[400..424]:");
	for (i = 0x400; i <= 0x424; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "tx[3000..301c]:");
	for (i = 0x3000; i <= 0x301c; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	if (rx_base) {
		len += sysfs_emit_at(buf, len, "rx[200000..20001c]:");
		for (i = 0x00; i <= 0x1c; i += 4)
			len += sysfs_emit_at(buf, len, " %08x",
					     readl(rx_base + i));
		len += sysfs_emit_at(buf, len, "\n");
		iounmap(rx_base);
	}

	iounmap(base);
	mutex_unlock(&ctrl->lock);

	return len;
}

static ssize_t shmem_boot_prep_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource res;
	void __iomem *base, *rx_base;
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	ret = cpboot_get_cp_rmem(dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < 0x201000)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	base = ioremap_wc(res.start, 0x4000);
	if (!base) {
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}

	rx_base = ioremap_wc(res.start + 0x200000, 0x100);
	if (!rx_base) {
		iounmap(base);
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}

	cpboot_zero_io(base, 0x0000, 0x0430);
	cpboot_zero_io(base, 0x3000, 0x0100);
	cpboot_zero_io(rx_base, 0x0000, 0x0100);

	if (val == 1) {
		writel(0x424f4f54, base + 0x0000); /* "BOOT" */
		writel(0x00000008, base + 0x3000);
		writel(0x00009100, base + 0x3004);
		wmb();
		writel(0x00000008, base + 0x0018); /* raw_tx_head = 8 */
	}

	wmb();
	iounmap(rx_base);
	iounmap(base);
	mutex_unlock(&ctrl->lock);

	dev_info(dev, "shmem_boot_prep=%u applied (base=%pa)\n", val,
		 &res.start);
	return count;
}

static ssize_t pci_optin_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return sysfs_emit(buf, "%u\n", READ_ONCE(cpboot_pci_optin) ? 1 : 0);
}

static ssize_t pci_optin_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	WRITE_ONCE(cpboot_pci_optin, val != 0);
	dev_info(dev, "pci_optin=%u\n", val);
	return count;
}

static ssize_t s2mpu_grant_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	bool granted;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctrl->lock);
	granted = ctrl->s2mpu_granted;
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%u\n", granted ? 1U : 0U);
}

static int cpboot_hsi2_set_s2mpu(struct device *dev, const struct resource *res,
				 unsigned long perm)
{
	struct arm_smccc_res hvc_res = {};

	mb();
	arm_smccc_hvc(EXYNOS_HVC_SET_S2MPU, EXYNOS_S2MPU_HSI2_ARG1,
		      (unsigned long)res->start,
		      (unsigned long)resource_size(res),
		      perm, 0, 0, 0, &hvc_res);
	mb();

	dev_info(dev,
		 "s2mpu hsi2 region=%s base=%pa size=%#zx perm=%lu ret=%#lx\n",
		 res->name ? res->name : "unknown",
		 &res->start, (size_t)resource_size(res), perm, hvc_res.a0);

	return hvc_res.a0 ? -EIO : 0;
}

static ssize_t s2mpu_grant_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource *regions;
	unsigned int val;
	int nreg, i, ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	nreg = of_reserved_mem_region_count(dev->of_node);
	if (nreg < 0)
		return nreg;
	if (!nreg)
		return -ENODEV;

	regions = kcalloc(nreg, sizeof(*regions), GFP_KERNEL);
	if (!regions)
		return -ENOMEM;

	for (i = 0; i < nreg; i++) {
		ret = of_reserved_mem_region_to_resource(dev->of_node, i,
							 &regions[i]);
		if (ret)
			goto out_free;
		if (!resource_size(&regions[i]) ||
		    !IS_ALIGNED(regions[i].start, SZ_64K) ||
		    !IS_ALIGNED(resource_size(&regions[i]), SZ_64K)) {
			ret = -EINVAL;
			goto out_free;
		}
	}

	mutex_lock(&ctrl->lock);
	if (ctrl->s2mpu_granted == !!val) {
		mutex_unlock(&ctrl->lock);
		ret = 0;
		goto out_free;
	}

	if (val) {
		for (i = 0; i < nreg; i++) {
			ret = cpboot_hsi2_set_s2mpu(dev, &regions[i],
						    EXYNOS_S2MPU_READ_WRITE);
			if (ret) {
				while (i-- > 0)
					cpboot_hsi2_set_s2mpu(dev, &regions[i],
							      EXYNOS_S2MPU_NO_ACCESS);
				mutex_unlock(&ctrl->lock);
				goto out_free;
			}
		}
		ctrl->s2mpu_granted = true;
	} else {
		int err = 0;

		for (i = 0; i < nreg; i++) {
			ret = cpboot_hsi2_set_s2mpu(dev, &regions[i],
						    EXYNOS_S2MPU_NO_ACCESS);
			if (ret && !err)
				err = ret;
		}
		if (!err)
			ctrl->s2mpu_granted = false;
		ret = err;
	}
	mutex_unlock(&ctrl->lock);

out_free:
	kfree(regions);
	return ret ? ret : count;
}

static int exynos_cpboot_shmem_open(struct inode *inode, struct file *filp)
{
	struct cpboot_rmem_dev *rdev = container_of(filp->private_data,
						    struct cpboot_rmem_dev,
						    misc);
	struct exynos_cpboot_ctrl *ctrl = rdev->ctrl;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctrl->lock);
	if (!rdev->res_valid) {
		mutex_unlock(&ctrl->lock);
		return -ENODEV;
	}
	if (!rdev->base) {
		rdev->base = ioremap_wc(rdev->res.start,
					resource_size(&rdev->res));
		if (!rdev->base) {
			mutex_unlock(&ctrl->lock);
			return -ENOMEM;
		}
	}
	rdev->open_cnt++;
	mutex_unlock(&ctrl->lock);

	return 0;
}

static int exynos_cpboot_shmem_release(struct inode *inode, struct file *filp)
{
	struct cpboot_rmem_dev *rdev = container_of(filp->private_data,
						    struct cpboot_rmem_dev,
						    misc);
	struct exynos_cpboot_ctrl *ctrl = rdev->ctrl;

	mutex_lock(&ctrl->lock);
	if (rdev->open_cnt > 0)
		rdev->open_cnt--;
	if (!rdev->open_cnt && rdev->base) {
		iounmap(rdev->base);
		rdev->base = NULL;
	}
	mutex_unlock(&ctrl->lock);

	return 0;
}

static loff_t exynos_cpboot_shmem_llseek(struct file *filp, loff_t offset,
					 int whence)
{
	struct cpboot_rmem_dev *rdev = container_of(filp->private_data,
						    struct cpboot_rmem_dev,
						    misc);

	if (!rdev->res_valid)
		return -ENODEV;

	return fixed_size_llseek(filp, offset, whence,
				 resource_size(&rdev->res));
}

static int cpboot_shmem_prepare_xfer(struct file *filp, size_t count, loff_t pos,
				     bool is_write,
				     struct cpboot_rmem_dev **rdev_out,
				     size_t *len_out)
{
	struct cpboot_rmem_dev *rdev = container_of(filp->private_data,
						    struct cpboot_rmem_dev,
						    misc);
	resource_size_t size;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!rdev->res_valid)
		return -ENODEV;
	if (pos < 0)
		return -EINVAL;

	size = resource_size(&rdev->res);
	if (pos >= size)
		return is_write ? -ENOSPC : 0;

	*rdev_out = rdev;
	*len_out = min_t(size_t, count, min_t(u64, size - pos, SZ_2M));
	return 1;
}

static ssize_t exynos_cpboot_shmem_read(struct file *filp, char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct cpboot_rmem_dev *rdev;
	size_t len;
	void *kbuf;
	int ret;

	ret = cpboot_shmem_prepare_xfer(filp, count, *ppos, false, &rdev, &len);
	if (ret <= 0)
		return ret;
	if (!len)
		return 0;

	kbuf = kvmalloc(len, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	mutex_lock(&rdev->ctrl->lock);
	if (!rdev->base) {
		mutex_unlock(&rdev->ctrl->lock);
		kvfree(kbuf);
		return -ENODEV;
	}
	rmb();
	memcpy_fromio(kbuf, rdev->base + *ppos, len);
	mutex_unlock(&rdev->ctrl->lock);

	if (copy_to_user(ubuf, kbuf, len)) {
		kvfree(kbuf);
		return -EFAULT;
	}

	kvfree(kbuf);
	*ppos += len;
	return len;
}

static ssize_t exynos_cpboot_shmem_write(struct file *filp,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	struct cpboot_rmem_dev *rdev;
	size_t len;
	void *kbuf;
	int ret;

	ret = cpboot_shmem_prepare_xfer(filp, count, *ppos, true, &rdev, &len);
	if (ret <= 0)
		return ret;
	if (!len)
		return 0;

	kbuf = kvmalloc(len, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	if (copy_from_user(kbuf, ubuf, len)) {
		kvfree(kbuf);
		return -EFAULT;
	}

	mutex_lock(&rdev->ctrl->lock);
	if (!rdev->base) {
		mutex_unlock(&rdev->ctrl->lock);
		kvfree(kbuf);
		return -ENODEV;
	}
	memcpy_toio(rdev->base + *ppos, kbuf, len);
	wmb();
	mutex_unlock(&rdev->ctrl->lock);

	kvfree(kbuf);
	*ppos += len;
	return len;
}

static const struct file_operations exynos_cpboot_shmem_fops = {
	.owner = THIS_MODULE,
	.open = exynos_cpboot_shmem_open,
	.release = exynos_cpboot_shmem_release,
	.llseek = exynos_cpboot_shmem_llseek,
	.read = exynos_cpboot_shmem_read,
	.write = exynos_cpboot_shmem_write,
};

static DEVICE_ATTR(status, 0400, status_show, NULL);
static DEVICE_ATTR(cp_power, 0600, cp_power_show, cp_power_store);
static DEVICE_ATTR(ap2cp_wake, 0600, ap2cp_wake_show, ap2cp_wake_store);
static DEVICE_ATTR(shmem_dump, 0400, shmem_dump_show, NULL);
static DEVICE_ATTR(shmem_boot_prep, 0200, NULL, shmem_boot_prep_store);
static DEVICE_ATTR(pci_optin, 0600, pci_optin_show, pci_optin_store);
static DEVICE_ATTR(s2mpu_grant, 0600, s2mpu_grant_show, s2mpu_grant_store);

static struct attribute *exynos_cpboot_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_cp_power.attr,
	&dev_attr_ap2cp_wake.attr,
	&dev_attr_shmem_dump.attr,
	&dev_attr_shmem_boot_prep.attr,
	&dev_attr_pci_optin.attr,
	&dev_attr_s2mpu_grant.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos_cpboot);

static void cpboot_register_rmem(struct exynos_cpboot_ctrl *ctrl, unsigned int idx)
{
	struct cpboot_rmem_dev *rdev = &ctrl->rmem[idx];
	struct device *dev = ctrl->dev;
	int ret;

	ret = of_reserved_mem_region_to_resource(dev->of_node, idx, &rdev->res);
	if (ret || !resource_size(&rdev->res))
		return;

	rdev->ctrl = ctrl;
	rdev->res_valid = true;
	rdev->misc.minor = MISC_DYNAMIC_MINOR;
	rdev->misc.name = cpboot_rmem_names[idx];
	rdev->misc.fops = &exynos_cpboot_shmem_fops;
	rdev->misc.mode = 0600;
	rdev->misc.parent = dev;
	ret = misc_register(&rdev->misc);
	if (ret) {
		rdev->res_valid = false;
		dev_warn(dev, "failed to register /dev/%s: %d\n",
			 cpboot_rmem_names[idx], ret);
	}
}

static int exynos_cpboot_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos_cpboot_ctrl *ctrl;
	int vals[CPBOOT_NUM_GPIOS];
	int i;

	ctrl = devm_kzalloc(dev, sizeof(*ctrl), GFP_KERNEL);
	if (!ctrl)
		return -ENOMEM;

	ctrl->dev = dev;
	mutex_init(&ctrl->lock);

	ctrl->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ctrl->pinctrl))
		return dev_err_probe(dev, PTR_ERR(ctrl->pinctrl),
				     "failed to get pinctrl\n");
	ctrl->pinctrl_active = pinctrl_lookup_state(ctrl->pinctrl, "active");
	if (IS_ERR(ctrl->pinctrl_active))
		return dev_err_probe(dev, PTR_ERR(ctrl->pinctrl_active),
				     "failed to lookup active pinctrl state\n");

	for (i = 0; i < CPBOOT_NUM_GPIOS; i++) {
		ctrl->gpios[i] = devm_gpiod_get(dev, cpboot_gpio_names[i],
						GPIOD_ASIS);
		if (IS_ERR(ctrl->gpios[i]))
			return dev_err_probe(dev, PTR_ERR(ctrl->gpios[i]),
					     "failed to get %s GPIO\n",
					     cpboot_gpio_names[i]);
	}

	platform_set_drvdata(pdev, ctrl);

	for (i = 0; i < CPBOOT_NUM_RMEM; i++)
		cpboot_register_rmem(ctrl, i);

	cpboot_read_vals(ctrl, vals);
	dev_info(dev,
		 "bound (stage 0 inert): cp_pwr_on=%d nreset_n=%d pda_active=%d ap2cp_wake=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d%s%s\n",
		 vals[CPBOOT_CP_PWR_ON], vals[CPBOOT_NRESET_N],
		 vals[CPBOOT_PDA_ACTIVE], vals[CPBOOT_AP2CP_WAKE],
		 vals[CPBOOT_CP_PS_HOLD], vals[CPBOOT_PHONE_ACTIVE],
		 vals[CPBOOT_CP2AP_WAKE],
		 ctrl->rmem[CPBOOT_RMEM_SHMEM].res_valid ? " /dev/cpboot_shmem" : "",
		 ctrl->rmem[CPBOOT_RMEM_PKTPROC].res_valid ? " /dev/cpboot_pktproc" : "");

	return 0;
}

static void exynos_cpboot_remove(struct platform_device *pdev)
{
	struct exynos_cpboot_ctrl *ctrl = platform_get_drvdata(pdev);
	int i;

	for (i = 0; i < CPBOOT_NUM_RMEM; i++) {
		if (ctrl->rmem[i].res_valid)
			misc_deregister(&ctrl->rmem[i].misc);
	}

	mutex_lock(&ctrl->lock);
	for (i = 0; i < CPBOOT_NUM_RMEM; i++) {
		if (ctrl->rmem[i].base) {
			iounmap(ctrl->rmem[i].base);
			ctrl->rmem[i].base = NULL;
		}
	}
	mutex_unlock(&ctrl->lock);
}

static const struct of_device_id exynos_cpboot_of_match[] = {
	{ .compatible = "samsung,c2s-cpboot-ctrl" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos_cpboot_of_match);

static struct platform_driver exynos_cpboot_driver = {
	.probe = exynos_cpboot_probe,
	.remove = exynos_cpboot_remove,
	.driver = {
		.name = "exynos-cpboot-ctrl",
		.of_match_table = exynos_cpboot_of_match,
		.dev_groups = exynos_cpboot_groups,
	},
};

struct shannon_cpboot_pci {
	struct pci_dev *pdev;
	void __iomem *bar0;
	resource_size_t bar0_len;
	struct mutex lock;
	u32 last_offset;
	u32 last_val;
	bool last_valid;
	atomic_t msi_count;
	int irq;
	struct work_struct msi_notify_work;
};

static void shannon_cpboot_pci_msi_notify_work(struct work_struct *work)
{
	struct shannon_cpboot_pci *priv =
		container_of(work, struct shannon_cpboot_pci, msi_notify_work);

	sysfs_notify(&priv->pdev->dev.kobj, NULL, "msi_count");
}

static irqreturn_t shannon_cpboot_pci_msi_irq(int irq, void *data)
{
	struct shannon_cpboot_pci *priv = data;
	int count = atomic_inc_return(&priv->msi_count);

	if (count <= 8)
		pci_info(priv->pdev, "Shannon BOOT MSI received (irq=%d count=%d)\n",
			 irq, count);

	schedule_work(&priv->msi_notify_work);
	return IRQ_HANDLED;
}

static ssize_t msi_count_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv)
		return -ENODEV;

	return sysfs_emit(buf, "msi_count=%d irq=%d bar0_len=%pa\n",
			  atomic_read(&priv->msi_count), priv->irq,
			  &priv->bar0_len);
}

static ssize_t bar0_reg_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	u32 off, val;
	bool valid;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv)
		return -ENODEV;

	mutex_lock(&priv->lock);
	off = priv->last_offset;
	val = priv->last_val;
	valid = priv->last_valid;
	mutex_unlock(&priv->lock);

	return sysfs_emit(buf, "offset=%#x val=%#010x valid=%u\n",
			  off, val, valid ? 1U : 0U);
}

static ssize_t bar0_reg_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	u32 off, val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv || !priv->bar0)
		return -ENODEV;

	ret = kstrtou32(buf, 0, &off);
	if (ret)
		return ret;
	if (!IS_ALIGNED(off, 4) || (resource_size_t)off + 4 > priv->bar0_len)
		return -EINVAL;

	mutex_lock(&priv->lock);
	val = ioread32(priv->bar0 + off);
	priv->last_offset = off;
	priv->last_val = val;
	priv->last_valid = true;
	mutex_unlock(&priv->lock);

	pci_info(priv->pdev, "bar0[%#x] = %#010x\n", off, val);
	return count;
}

static ssize_t bar0_write_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	char tmp[48];
	char *p, *tok_off, *tok_val;
	u32 off, val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv || !priv->bar0)
		return -ENODEV;
	if (count >= sizeof(tmp))
		return -EINVAL;

	memcpy(tmp, buf, count);
	tmp[count] = '\0';
	p = skip_spaces(tmp);
	tok_off = strsep(&p, " \t\n\r");
	if (!tok_off || !*tok_off || !p)
		return -EINVAL;
	p = skip_spaces(p);
	tok_val = strsep(&p, " \t\n\r");
	if (!tok_val || !*tok_val)
		return -EINVAL;
	if (p && *skip_spaces(p))
		return -EINVAL;

	ret = kstrtou32(tok_off, 0, &off);
	if (ret)
		return ret;
	ret = kstrtou32(tok_val, 0, &val);
	if (ret)
		return ret;
	if (!IS_ALIGNED(off, 4) || (resource_size_t)off + 4 > priv->bar0_len)
		return -EINVAL;

	mutex_lock(&priv->lock);
	iowrite32(val, priv->bar0 + off);
	wmb();
	priv->last_offset = off;
	priv->last_val = val;
	priv->last_valid = true;
	mutex_unlock(&priv->lock);

	pci_info(priv->pdev, "bar0[%#x] <= %#010x\n", off, val);
	return count;
}

static DEVICE_ATTR(msi_count, 0400, msi_count_show, NULL);
static DEVICE_ATTR(bar0_reg, 0600, bar0_reg_show, bar0_reg_store);
static DEVICE_ATTR(bar0_write, 0200, NULL, bar0_write_store);

static struct attribute *shannon_cpboot_pci_attrs[] = {
	&dev_attr_msi_count.attr,
	&dev_attr_bar0_reg.attr,
	&dev_attr_bar0_write.attr,
	NULL,
};
ATTRIBUTE_GROUPS(shannon_cpboot_pci);

static int shannon_cpboot_pci_probe(struct pci_dev *pdev,
				    const struct pci_device_id *id)
{
	struct shannon_cpboot_pci *priv;
	u16 cmd = 0, msi_ctrl = 0, msi_data = 0;
	u32 addr_lo = 0, addr_hi = 0;
	int msi_cap;
	int nvec;
	int ret;

	if (!READ_ONCE(cpboot_pci_optin))
		return -ENODEV;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->pdev = pdev;
	mutex_init(&priv->lock);
	atomic_set(&priv->msi_count, 0);

	ret = pci_enable_device(pdev);
	if (ret) {
		pci_err(pdev, "pci_enable_device failed: %d\n", ret);
		goto err_free_priv;
	}

	ret = pci_request_region(pdev, 0, "shannon-cpboot-pci");
	if (ret) {
		pci_err(pdev, "pci_request_region(BAR0) failed: %d\n", ret);
		goto err_disable_dev;
	}

	priv->bar0_len = pci_resource_len(pdev, 0);
	priv->bar0 = pci_iomap(pdev, 0, 0);
	if (!priv->bar0) {
		pci_err(pdev, "pci_iomap(BAR0) failed\n");
		ret = -ENOMEM;
		goto err_release_bar0;
	}

	pci_set_master(pdev);

	nvec = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSI);
	if (nvec < 0) {
		pci_err(pdev, "pci_alloc_irq_vectors(MSI) failed: %d\n", nvec);
		ret = nvec;
		goto err_unmap_bar0;
	}

	priv->irq = pci_irq_vector(pdev, 0);
	INIT_WORK(&priv->msi_notify_work, shannon_cpboot_pci_msi_notify_work);
	ret = request_irq(priv->irq, shannon_cpboot_pci_msi_irq, 0,
			  "shannon-cpboot-pci", priv);
	if (ret) {
		pci_err(pdev, "request_irq(%d) failed: %d\n", priv->irq, ret);
		goto err_free_vecs;
	}

	pci_set_drvdata(pdev, priv);

	pci_read_config_word(pdev, PCI_COMMAND, &cmd);
	msi_cap = pci_find_capability(pdev, PCI_CAP_ID_MSI);
	if (msi_cap) {
		pci_read_config_word(pdev, msi_cap + PCI_MSI_FLAGS, &msi_ctrl);
		pci_read_config_dword(pdev, msi_cap + PCI_MSI_ADDRESS_LO,
				      &addr_lo);
		if (msi_ctrl & PCI_MSI_FLAGS_64BIT) {
			pci_read_config_dword(pdev,
					      msi_cap + PCI_MSI_ADDRESS_HI,
					      &addr_hi);
			pci_read_config_word(pdev, msi_cap + PCI_MSI_DATA_64,
					     &msi_data);
		} else {
			pci_read_config_word(pdev, msi_cap + PCI_MSI_DATA_32,
					     &msi_data);
		}
	}

	pci_info(pdev,
		 "Shannon BOOT PCI opt-in enabled: cmd=%#06x nvec=%d irq=%d bar0=%pa msi_cap=%#x ctrl=%#06x addr=%#x:%08x data=%#06x\n",
		 cmd, nvec, priv->irq, &priv->bar0_len, msi_cap, msi_ctrl,
		 addr_hi, addr_lo, msi_data);
	return 0;

err_free_vecs:
	pci_free_irq_vectors(pdev);
err_unmap_bar0:
	pci_iounmap(pdev, priv->bar0);
err_release_bar0:
	pci_release_region(pdev, 0);
err_disable_dev:
	pci_disable_device(pdev);
err_free_priv:
	kfree(priv);
	return ret;
}

static void shannon_cpboot_pci_remove(struct pci_dev *pdev)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(pdev);

	if (priv) {
		pci_set_drvdata(pdev, NULL);
		free_irq(priv->irq, priv);
		cancel_work_sync(&priv->msi_notify_work);
		pci_free_irq_vectors(pdev);
		pci_iounmap(pdev, priv->bar0);
		pci_release_region(pdev, 0);
		pci_disable_device(pdev);
		kfree(priv);
	} else {
		pci_free_irq_vectors(pdev);
		pci_disable_device(pdev);
	}
	pci_info(pdev, "Shannon BOOT PCI opt-in disabled\n");
}

static const struct pci_device_id shannon_cpboot_pci_ids[] = {
	{
		PCI_DEVICE(PCI_VENDOR_ID_SAMSUNG, 0xa5a5),
		.class = PCI_CLASS_COMMUNICATION_MODEM << 8,
		.class_mask = 0xffff00,
	},
	{ }
};

static struct pci_driver shannon_cpboot_pci_driver = {
	.name = "shannon-cpboot-pci",
	.id_table = shannon_cpboot_pci_ids,
	.probe = shannon_cpboot_pci_probe,
	.remove = shannon_cpboot_pci_remove,
	.dev_groups = shannon_cpboot_pci_groups,
};

static int __init exynos_cpboot_init(void)
{
	int ret;

	ret = platform_driver_register(&exynos_cpboot_driver);
	if (ret)
		return ret;

	ret = pci_register_driver(&shannon_cpboot_pci_driver);
	if (ret) {
		platform_driver_unregister(&exynos_cpboot_driver);
		return ret;
	}

	return 0;
}

static void __exit exynos_cpboot_exit(void)
{
	pci_unregister_driver(&shannon_cpboot_pci_driver);
	platform_driver_unregister(&exynos_cpboot_driver);
}

module_init(exynos_cpboot_init);
module_exit(exynos_cpboot_exit);

MODULE_DESCRIPTION("Exynos Shannon 5123 CP boot GPIO controller");
MODULE_LICENSE("GPL");
