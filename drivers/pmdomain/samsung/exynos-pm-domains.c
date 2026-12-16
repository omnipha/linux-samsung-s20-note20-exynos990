// SPDX-License-Identifier: GPL-2.0
//
// Exynos Generic power domain support.
//
// Copyright (c) 2012 Samsung Electronics Co., Ltd.
//		http://www.samsung.com
//
// Implementation of Exynos specific power domain control which is used in
// conjunction with runtime-pm. Support for both device-tree and non-device-tree
// based power domain support is included.

#include <linux/io.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/pm_domain.h>
#include <linux/delay.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/pm_runtime.h>
#include <linux/arm-smccc.h>

#define SMC_CMD_PREPARE_PD_ONOFF	0x82000410
#define EXYNOS_GET_IN_PD_DOWN		0
#define EXYNOS_WAKEUP_PD_DOWN		1
#define RUNTIME_PM_TZPC_GROUP		2

struct exynos_pm_domain_config {
	/* Value for LOCAL_PWR_CFG and STATUS fields for each domain */
	u32 local_pwr_cfg;
	bool always_on;
};

/*
 * Exynos specific wrapper around the generic power domain
 */
struct exynos_pm_domain {
	void __iomem *base;
	struct generic_pm_domain pd;
	u32 local_pwr_cfg;
	u32 need_smc;
	struct device *dev;
	struct mutex optin_lock;
	struct clk_bulk_data *clks;
	int nr_clks;
	bool boot_inert;
	bool optin_armed;
	bool optin_clks_on;
};

static int exynos_pd_tzpc(struct exynos_pm_domain *pd, bool power_on)
{
	struct arm_smccc_res res;

	if (!pd->need_smc)
		return 0;

	arm_smccc_smc(SMC_CMD_PREPARE_PD_ONOFF,
		      power_on ? EXYNOS_WAKEUP_PD_DOWN : EXYNOS_GET_IN_PD_DOWN,
		      pd->need_smc, RUNTIME_PM_TZPC_GROUP,
		      0, 0, 0, 0, &res);
	if (res.a0)
		pr_err("Power domain %s TZPC %s failed: %#lx\n",
		       pd->pd.name, power_on ? "restore" : "save", res.a0);

	return (int)res.a0;
}

static int exynos_pd_power(struct generic_pm_domain *domain, bool power_on)
{
	struct exynos_pm_domain *pd;
	void __iomem *base;
	u32 timeout, pwr;
	char *op;

	pd = container_of(domain, struct exynos_pm_domain, pd);
	if (pd->boot_inert && !pd->optin_armed)
		return 0;

	base = pd->base;

	if (!power_on) {
		int ret = exynos_pd_tzpc(pd, false);

		if (ret)
			return ret;
	}

	pwr = power_on ? pd->local_pwr_cfg : 0;
	writel_relaxed(pwr, base);

	/* Wait max 1ms */
	timeout = 10;

	while ((readl_relaxed(base + 0x4) & pd->local_pwr_cfg) != pwr) {
		if (!timeout) {
			op = (power_on) ? "enable" : "disable";
			pr_err("Power domain %s %s failed\n", domain->name, op);
			return -ETIMEDOUT;
		}
		timeout--;
		cpu_relax();
		usleep_range(80, 100);
	}

	if (power_on)
		return exynos_pd_tzpc(pd, true);

	return 0;
}

static int exynos_pd_power_on(struct generic_pm_domain *domain)
{
	return exynos_pd_power(domain, true);
}

static int exynos_pd_power_off(struct generic_pm_domain *domain)
{
	return exynos_pd_power(domain, false);
}

static const struct exynos_pm_domain_config exynos4210_cfg = {
	.local_pwr_cfg		= 0x7,
};

static const struct exynos_pm_domain_config exynos5433_cfg = {
	.local_pwr_cfg		= 0xf,
};

/* Exynos 990: the G3D (GPU) domain reports power state in bit 0 only.
 * Polling for the 3-bit 0x7 mask never matches and the enable times out.
 * Keep the domain always-on once powered up (GENPD_FLAG_ALWAYS_ON): mainline
 * has no CMU_G3D clock driver or PMUCAL/TZPC (need_smc 0x18410204) restore
 * sequence, so powering off G3D on Panfrost's 50 ms runtime-PM autosuspend
 * leaves the GPU unable to complete soft reset on resume (issue #22, diag28). */
static const struct exynos_pm_domain_config exynos990_cfg = {
	.local_pwr_cfg		= 0x1,
	.always_on		= true,
};

static ssize_t pd_optin_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_pm_domain *pd = dev_get_drvdata(dev);
	u32 status;

	mutex_lock(&pd->optin_lock);
	status = readl_relaxed(pd->base + 0x4);
	mutex_unlock(&pd->optin_lock);

	return sysfs_emit(buf, "armed=%d clks=%d status=%#x\n",
			  pd->optin_armed, pd->optin_clks_on, status);
}

static ssize_t pd_optin_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct exynos_pm_domain *pd = dev_get_drvdata(dev);
	unsigned int mode;
	int ret = 0;

	ret = kstrtouint(buf, 0, &mode);
	if (ret)
		return ret;
	if (mode > 2)
		return -EINVAL;

	mutex_lock(&pd->optin_lock);
	if (mode == 0) {
		if (pd->optin_armed) {
			ret = exynos_pd_power_off(&pd->pd);
			dev_info(dev, "pd_optin(0): power_off ret=%d status=%#x\n",
				 ret, readl_relaxed(pd->base + 0x4));
			pd->optin_armed = false;
		}
		if (pd->optin_clks_on) {
			clk_bulk_disable_unprepare(pd->nr_clks, pd->clks);
			pd->optin_clks_on = false;
		}
		mutex_unlock(&pd->optin_lock);
		return ret ? ret : count;
	}

	if (mode == 2 && !pd->optin_clks_on) {
		if (!pd->nr_clks) {
			ret = devm_clk_bulk_get_all(pd->dev, &pd->clks);
			if (ret < 0) {
				dev_err(dev, "pd_optin(2): clk_bulk_get_all failed: %d\n",
					ret);
				mutex_unlock(&pd->optin_lock);
				return ret;
			}
			pd->nr_clks = ret;
		}
		ret = clk_bulk_prepare_enable(pd->nr_clks, pd->clks);
		if (ret) {
			dev_err(dev, "pd_optin(2): clk_bulk_prepare_enable failed: %d\n",
				ret);
			mutex_unlock(&pd->optin_lock);
			return ret;
		}
		pd->optin_clks_on = true;
		dev_info(dev, "pd_optin(2): enabled %d clocks\n", pd->nr_clks);
	}

	pd->optin_armed = true;
	ret = exynos_pd_power_on(&pd->pd);
	dev_info(dev, "pd_optin(%u): power_on ret=%d status=%#x\n",
		 mode, ret, readl_relaxed(pd->base + 0x4));
	mutex_unlock(&pd->optin_lock);

	return ret ? ret : count;
}

static DEVICE_ATTR(pd_optin, 0600, pd_optin_show, pd_optin_store);

static const struct of_device_id exynos_pm_domain_of_match[] = {
	{
		.compatible = "samsung,exynos990-pd",
		.data = &exynos990_cfg,
	}, {
		.compatible = "samsung,exynos4210-pd",
		.data = &exynos4210_cfg,
	}, {
		.compatible = "samsung,exynos5433-pd",
		.data = &exynos5433_cfg,
	},
	{ },
};

static const char *exynos_get_domain_name(struct device *dev,
					  struct device_node *node)
{
	const char *name;

	if (of_property_read_string(node, "label", &name) < 0)
		name = kbasename(node->full_name);
	return devm_kstrdup_const(dev, name, GFP_KERNEL);
}

static int exynos_pd_probe(struct platform_device *pdev)
{
	const struct exynos_pm_domain_config *pm_domain_cfg;
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct of_phandle_args child, parent;
	struct exynos_pm_domain *pd;
	int on, ret;

	pm_domain_cfg = of_device_get_match_data(dev);
	pd = devm_kzalloc(dev, sizeof(*pd), GFP_KERNEL);
	if (!pd)
		return -ENOMEM;

	pd->pd.name = exynos_get_domain_name(dev, np);
	if (!pd->pd.name)
		return -ENOMEM;

	pd->base = of_iomap(np, 0);
	if (!pd->base)
		return -ENODEV;

	pd->pd.power_off = exynos_pd_power_off;
	pd->pd.power_on = exynos_pd_power_on;
	pd->local_pwr_cfg = pm_domain_cfg->local_pwr_cfg;
	pd->dev = dev;
	mutex_init(&pd->optin_lock);
	pd->boot_inert = of_property_read_bool(np, "samsung,boot-inert");
	of_property_read_u32(np, "samsung,need-smc", &pd->need_smc);

	/*
	 * Some Samsung platforms with bootloaders turning on the splash-screen
	 * and handing it over to the kernel, requires the power-domains to be
	 * reset during boot.
	 */
	if (IS_ENABLED(CONFIG_ARM) &&
	    of_device_is_compatible(np, "samsung,exynos4210-pd"))
		exynos_pd_power_off(&pd->pd);

	on = readl_relaxed(pd->base + 0x4) & pd->local_pwr_cfg;
	if (pd->boot_inert) {
		dev_info(dev, "PM domain %s boot status=%d (boot-inert opt-in)\n",
			 pd->pd.name, !!on);
	} else if (pm_domain_cfg->always_on) {
		if (!on || pd->need_smc) {
			ret = exynos_pd_power_on(&pd->pd);
			if (ret) {
				iounmap(pd->base);
				return ret;
			}
			on = 1;
		}
		pd->pd.flags |= GENPD_FLAG_ALWAYS_ON;
	}

	ret = pm_genpd_init(&pd->pd, NULL, !on);
	if (ret) {
		iounmap(pd->base);
		return ret;
	}
	ret = of_genpd_add_provider_simple(np, &pd->pd);

	if (ret == 0 && of_parse_phandle_with_args(np, "power-domains",
				      "#power-domain-cells", 0, &parent) == 0) {
		child.np = np;
		child.args_count = 0;

		if (of_genpd_add_subdomain(&parent, &child))
			pr_warn("%pOF failed to add subdomain: %pOF\n",
				parent.np, child.np);
		else
			pr_info("%pOF has as child subdomain: %pOF.\n",
				parent.np, child.np);
	}

	pm_runtime_enable(dev);
	platform_set_drvdata(pdev, pd);
	if (pd->boot_inert) {
		ret = device_create_file(dev, &dev_attr_pd_optin);
		if (ret)
			dev_warn(dev, "failed to create pd_optin attr: %d\n",
				 ret);
	}
	return 0;
}

static struct platform_driver exynos_pd_driver = {
	.probe	= exynos_pd_probe,
	.driver	= {
		.name		= "exynos-pd",
		.of_match_table	= exynos_pm_domain_of_match,
		.suppress_bind_attrs = true,
	}
};

static __init int exynos4_pm_init_power_domain(void)
{
	return platform_driver_register(&exynos_pd_driver);
}
core_initcall(exynos4_pm_init_power_domain);
