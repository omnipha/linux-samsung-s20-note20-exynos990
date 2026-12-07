// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos Shannon 5123 CP boot GPIO controller for Galaxy Note20 Ultra (c2s).
 *
 * Boot-inert by design: probe() acquires all CP control/status GPIOs with
 * GPIOD_ASIS and performs no pin direction or level changes at boot. Power
 * sequencing is triggered exclusively post-boot via sysfs opt-in.
 */

#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_reserved_mem.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>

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

struct exynos_cpboot_ctrl {
	struct device *dev;
	struct gpio_desc *gpios[CPBOOT_NUM_GPIOS];
	struct pinctrl *pinctrl;
	struct pinctrl_state *pinctrl_active;
	struct mutex lock;
	unsigned int power_state;
	bool pinctrl_selected;
};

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

static ssize_t shmem_dump_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource res;
	void __iomem *base;
	const size_t dump_size = 0x1000;
	size_t i, nz_all = 0, nz_srinfo = 0;
	ssize_t first_nz = -1;
	int len = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0, &res);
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

	for (i = 0; i < dump_size; i += 4) {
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
			     nz_all, dump_size / 4, nz_srinfo, first_nz);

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

	iounmap(base);
	mutex_unlock(&ctrl->lock);

	return len;
}

static DEVICE_ATTR(status, 0400, status_show, NULL);
static DEVICE_ATTR(cp_power, 0600, cp_power_show, cp_power_store);
static DEVICE_ATTR(ap2cp_wake, 0600, ap2cp_wake_show, ap2cp_wake_store);
static DEVICE_ATTR(shmem_dump, 0400, shmem_dump_show, NULL);

static struct attribute *exynos_cpboot_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_cp_power.attr,
	&dev_attr_ap2cp_wake.attr,
	&dev_attr_shmem_dump.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos_cpboot);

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

	cpboot_read_vals(ctrl, vals);
	dev_info(dev,
		 "bound (stage 0 inert): cp_pwr_on=%d nreset_n=%d pda_active=%d ap2cp_wake=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d\n",
		 vals[CPBOOT_CP_PWR_ON], vals[CPBOOT_NRESET_N],
		 vals[CPBOOT_PDA_ACTIVE], vals[CPBOOT_AP2CP_WAKE],
		 vals[CPBOOT_CP_PS_HOLD], vals[CPBOOT_PHONE_ACTIVE],
		 vals[CPBOOT_CP2AP_WAKE]);

	return 0;
}

static const struct of_device_id exynos_cpboot_of_match[] = {
	{ .compatible = "samsung,c2s-cpboot-ctrl" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos_cpboot_of_match);

static struct platform_driver exynos_cpboot_driver = {
	.probe = exynos_cpboot_probe,
	.driver = {
		.name = "exynos-cpboot-ctrl",
		.of_match_table = exynos_cpboot_of_match,
		.dev_groups = exynos_cpboot_groups,
	},
};
module_platform_driver(exynos_cpboot_driver);

MODULE_DESCRIPTION("Exynos Shannon 5123 CP boot GPIO controller");
MODULE_LICENSE("GPL");
