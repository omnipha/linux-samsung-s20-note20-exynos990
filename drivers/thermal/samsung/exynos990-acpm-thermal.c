// SPDX-License-Identifier: GPL-2.0
/*
 * Thermal sensor driver for Exynos 990, via the ACPM firmware TMU channel.
 *
 * On Exynos 990 the TMU blocks are not driven directly over MMIO the way
 * exynos_tmu.c does for older SoCs (that driver stops at exynos7). Temperature
 * is read through the ACPM firmware, the same transport already used for the
 * PMIC and CPU DVFS: AP -> AP2APM mailbox -> APM (ACPM firmware) -> TMU.
 *
 * Sensor ids and the ACPM channel come from the r8s downstream device tree
 * (in ~/github_repos/ref/galaxy-s20fe-mainline-linux):
 *   acpm_tmu { acpm-ipc-channel = <9>; }
 *   BIG=0 MID=1 LITTLE=2 (TMU @0x10090000), G3D=3 ISP=4 NPU=5 (TMU @0x100A0000)
 *
 * Copyright (c) 2026 Bashir Hassan
 */

#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/thermal.h>

#define EXYNOS990_TMU_NUM_ZONES		6

/* Plausible silicon range; anything outside this is a bad ACPM transfer. */
#define EXYNOS990_TMU_TEMP_MIN		(-40)
#define EXYNOS990_TMU_TEMP_MAX		150

struct exynos990_tmu {
	struct acpm_handle *acpm;
	struct device *dev;
	unsigned int chan_id;
};

struct exynos990_tmu_zone {
	struct exynos990_tmu *tmu;
	u8 id;
};

static int exynos990_tmu_get_temp(struct thermal_zone_device *tz, int *temp)
{
	struct exynos990_tmu_zone *zone = thermal_zone_device_priv(tz);
	struct exynos990_tmu *tmu = zone->tmu;
	int ret, t = 0;

	ret = tmu->acpm->ops.tmu_ops.read_temp(tmu->acpm, tmu->chan_id, zone->id, &t);
	if (ret)
		return ret;

	/*
	 * Sanity-check before handing this to the thermal core. Reject
	 * implausible readings so an intermittent ACPM transfer glitch cannot
	 * trigger a spurious critical thermal shutdown.
	 */
	if (t < EXYNOS990_TMU_TEMP_MIN || t > EXYNOS990_TMU_TEMP_MAX) {
		dev_warn_ratelimited(tmu->dev,
				     "implausible temperature %d C from ACPM tz %u, ignoring\n",
				     t, zone->id);
		return -EAGAIN;
	}

	/* ACPM reports degrees Celsius; the thermal core wants millidegrees. */
	*temp = t * 1000;

	return 0;
}

static const struct thermal_zone_device_ops exynos990_tmu_ops = {
	.get_temp = exynos990_tmu_get_temp,
};

static int exynos990_tmu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos990_tmu *tmu;
	struct device_node *acpm_np;
	u32 chan_id;
	int i, ret, registered = 0;

	tmu = devm_kzalloc(dev, sizeof(*tmu), GFP_KERNEL);
	if (!tmu)
		return -ENOMEM;

	acpm_np = of_get_parent(dev->of_node);
	if (!acpm_np)
		return -ENODEV;

	tmu->acpm = devm_acpm_get_by_node(dev, acpm_np);
	of_node_put(acpm_np);
	if (IS_ERR(tmu->acpm))
		return dev_err_probe(dev, PTR_ERR(tmu->acpm),
				     "failed to get ACPM handle\n");

	if (of_property_read_u32(dev->of_node, "acpm-ipc-channel", &chan_id))
		return dev_err_probe(dev, -EINVAL,
				     "missing acpm-ipc-channel\n");
	tmu->chan_id = chan_id;
	tmu->dev = dev;

	ret = tmu->acpm->ops.tmu_ops.init(tmu->acpm, tmu->chan_id);
	if (ret)
		return dev_err_probe(dev, ret, "ACPM TMU init failed\n");

	for (i = 0; i < EXYNOS990_TMU_NUM_ZONES; i++) {
		struct thermal_zone_device *tzd;
		struct exynos990_tmu_zone *zone;

		zone = devm_kzalloc(dev, sizeof(*zone), GFP_KERNEL);
		if (!zone)
			return -ENOMEM;

		zone->tmu = tmu;
		zone->id = i;

		tzd = devm_thermal_of_zone_register(dev, i, zone,
						    &exynos990_tmu_ops);
		if (IS_ERR(tzd)) {
			if (PTR_ERR(tzd) == -ENODEV)
				continue;
			return dev_err_probe(dev, PTR_ERR(tzd),
					     "failed to register sensor %d\n", i);
		}

		tmu->acpm->ops.tmu_ops.tz_control(tmu->acpm, tmu->chan_id, i, true);
		thermal_zone_device_enable(tzd);
		registered++;
	}

	if (!registered)
		return dev_err_probe(dev, -ENODEV,
				     "no thermal zones described in DT\n");

	dev_info(dev, "Exynos990 ACPM TMU: %d zones on ACPM channel %u\n",
		 registered, tmu->chan_id);

	return 0;
}

static const struct of_device_id exynos990_tmu_match[] = {
	{ .compatible = "samsung,exynos990-acpm-tmu" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos990_tmu_match);

static struct platform_driver exynos990_tmu_driver = {
	.driver = {
		.name = "exynos990-acpm-tmu",
		.of_match_table = exynos990_tmu_match,
	},
	.probe = exynos990_tmu_probe,
};
module_platform_driver(exynos990_tmu_driver);

MODULE_DESCRIPTION("Exynos 990 ACPM thermal sensor driver");
MODULE_LICENSE("GPL");
