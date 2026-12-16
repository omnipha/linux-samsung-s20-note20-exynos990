// SPDX-License-Identifier: GPL-2.0
/*
 * S2MPS19 PMIC regulators on Exynos 990, driven over the ACPM firmware channel.
 *
 * Copyright (c) 2026 Bashir Hassan
 */

#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

#define S2MPS19_TYPE_PMIC		0x01
#define S2MPS19_SPEEDY_CHAN		0
#define S2MPS22_SPEEDY_CHAN		1

/* Enable field is bits [7:6]; opmode 0x3 = on. */
#define S2MPS19_ENABLE_SHIFT		6
#define S2MPS19_ENABLE_MASK		(0x03 << S2MPS19_ENABLE_SHIFT)
#define S2MPS19_ENABLE_ON		(0x03 << S2MPS19_ENABLE_SHIFT)

/* S2MPS19 control registers */
#define S2MPS19_REG_B4M_CTRL		0x26
#define S2MPS19_REG_LDO2CTRL		0x47
#define S2MPS19_REG_LDO15CTRL		0x54
#define S2MPS19_REG_LDO20CTRL		0x59
#define S2MPS19_REG_LDO21CTRL		0x5a
#define S2MPS19_REG_LDO22CTRL		0x5b
#define S2MPS19_REG_LDO24CTRL		0x5d
#define S2MPS19_REG_LDO26CTRL		0x5f
#define S2MPS19_REG_LDO27CTRL		0x60

/* S2MPS22 sub-PMIC control registers */
#define S2MPS22_REG_LDO5S_CTRL		0x2e
#define S2MPS22_REG_LDO6S_CTRL		0x2f

struct s2mps_acpm_chip {
	const char *name;
	u8 speedy_chan;
	const struct regulator_desc *regulators;
	unsigned int num_regulators;
};

struct s2mps19_acpm {
	struct acpm_handle *acpm;
	unsigned int chan_id;
	u8 speedy_chan;
	struct device *dev;
};

static int s2mps19_acpm_enable(struct regulator_dev *rdev)
{
	struct s2mps19_acpm *pmic = rdev_get_drvdata(rdev);
	int ret;
	u8 val = 0;

	ret = pmic->acpm->ops->pmic.update_reg(pmic->acpm, pmic->chan_id,
					       S2MPS19_TYPE_PMIC,
					       rdev->desc->enable_reg,
					       pmic->speedy_chan,
					       S2MPS19_ENABLE_ON,
					       S2MPS19_ENABLE_MASK);
	pmic->acpm->ops->pmic.read_reg(pmic->acpm, pmic->chan_id,
				       S2MPS19_TYPE_PMIC, rdev->desc->enable_reg,
				       pmic->speedy_chan, &val);
	dev_info(pmic->dev, "enable %s: reg 0x%02x update ret=%d readback=0x%02x\n",
		 rdev->desc->name, rdev->desc->enable_reg, ret, val);
	return ret;
}

static int s2mps19_acpm_disable(struct regulator_dev *rdev)
{
	struct s2mps19_acpm *pmic = rdev_get_drvdata(rdev);

	return pmic->acpm->ops->pmic.update_reg(pmic->acpm, pmic->chan_id,
						S2MPS19_TYPE_PMIC,
						rdev->desc->enable_reg,
						pmic->speedy_chan,
						0, S2MPS19_ENABLE_MASK);
}

static int s2mps19_acpm_is_enabled(struct regulator_dev *rdev)
{
	struct s2mps19_acpm *pmic = rdev_get_drvdata(rdev);
	u8 val = 0;
	int ret;

	ret = pmic->acpm->ops->pmic.read_reg(pmic->acpm, pmic->chan_id,
					     S2MPS19_TYPE_PMIC,
					     rdev->desc->enable_reg,
					     pmic->speedy_chan, &val);
	if (ret) {
		dev_warn_ratelimited(pmic->dev, "is_enabled read failed: %d\n", ret);
		return ret;
	}

	return (val & S2MPS19_ENABLE_MASK) ? 1 : 0;
}

static const struct regulator_ops s2mps19_acpm_ops = {
	.enable		= s2mps19_acpm_enable,
	.disable	= s2mps19_acpm_disable,
	.is_enabled	= s2mps19_acpm_is_enabled,
};

#define S2MPS19_ACPM_DESC(_name, _of, _reg, _uv)			\
	{								\
		.name		= _name,				\
		.of_match	= of_match_ptr(_of),			\
		.regulators_node = of_match_ptr("regulators"),		\
		.id		= 0,					\
		.ops		= &s2mps19_acpm_ops,			\
		.type		= REGULATOR_VOLTAGE,			\
		.owner		= THIS_MODULE,				\
		.enable_reg	= _reg,					\
		.enable_mask	= S2MPS19_ENABLE_MASK,			\
		.n_voltages	= 1,					\
		.fixed_uV	= _uv,					\
		.enable_time	= 130,					\
	}

static const struct regulator_desc s2mps19_acpm_regulators[] = {
	/* BUCK4M = VDD_WIFI_0P95 on S20 (QCA6390); absent on c2s (BCM4375). */
	S2MPS19_ACPM_DESC("BUCK4M", "buck4m", S2MPS19_REG_B4M_CTRL, 950000),
	/* LDO2 = vqmmc */
	S2MPS19_ACPM_DESC("LDO2", "ldo2", S2MPS19_REG_LDO2CTRL, 1800000),
	/* LDO15 = vmmc */
	S2MPS19_ACPM_DESC("LDO15", "ldo15", S2MPS19_REG_LDO15CTRL, 2950000),
	/* LDO20 = VDD_AF_OIS_VM_2P8_SUB */
	S2MPS19_ACPM_DESC("LDO20", "ldo20", S2MPS19_REG_LDO20CTRL, 2800000),
	/* LDO21 = vdd_mcu_1p8 */
	S2MPS19_ACPM_DESC("LDO21", "ldo21", S2MPS19_REG_LDO21CTRL, 1800000),
	/* LDO22 = VDD_NFC_1P8 */
	S2MPS19_ACPM_DESC("LDO22", "ldo22", S2MPS19_REG_LDO22CTRL, 1800000),
	/* LDO24 = VDD_GRIP_3P3 */
	S2MPS19_ACPM_DESC("LDO24", "ldo24", S2MPS19_REG_LDO24CTRL, 3300000),
	/* LDO26 = VDD_FLICKER_1P8 */
	S2MPS19_ACPM_DESC("LDO26", "ldo26", S2MPS19_REG_LDO26CTRL, 1800000),
	/* LDO27 = wacom_avdd */
	S2MPS19_ACPM_DESC("LDO27", "ldo27", S2MPS19_REG_LDO27CTRL, 3200000),
};

static const struct regulator_desc s2mps22_acpm_regulators[] = {
	/* LDO5S = VDD_MIPI_CSI_0P85_AP */
	S2MPS19_ACPM_DESC("LDO5S", "ldo5s", S2MPS22_REG_LDO5S_CTRL, 850000),
	/* LDO6S = VDD_MIPI_CSI_1P8_AP */
	S2MPS19_ACPM_DESC("LDO6S", "ldo6s", S2MPS22_REG_LDO6S_CTRL, 1800000),
};

static const struct s2mps_acpm_chip s2mps19_acpm_chip = {
	.name = "S2MPS19",
	.speedy_chan = S2MPS19_SPEEDY_CHAN,
	.regulators = s2mps19_acpm_regulators,
	.num_regulators = ARRAY_SIZE(s2mps19_acpm_regulators),
};

static const struct s2mps_acpm_chip s2mps22_acpm_chip = {
	.name = "S2MPS22",
	.speedy_chan = S2MPS22_SPEEDY_CHAN,
	.regulators = s2mps22_acpm_regulators,
	.num_regulators = ARRAY_SIZE(s2mps22_acpm_regulators),
};

static int s2mps19_acpm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct s2mps_acpm_chip *chip;
	struct regulator_config config = { };
	struct s2mps19_acpm *pmic;
	struct device_node *acpm_np, *regs_np;
	u32 chan_id;
	int i;

	chip = of_device_get_match_data(dev);
	if (!chip)
		return -EINVAL;

	pmic = devm_kzalloc(dev, sizeof(*pmic), GFP_KERNEL);
	if (!pmic)
		return -ENOMEM;

	acpm_np = of_get_parent(dev->of_node);
	if (!acpm_np)
		return -ENODEV;

	pmic->acpm = devm_acpm_get_by_node(dev, acpm_np);
	of_node_put(acpm_np);
	if (IS_ERR(pmic->acpm))
		return dev_err_probe(dev, PTR_ERR(pmic->acpm),
				     "failed to get ACPM handle\n");

	if (of_property_read_u32(dev->of_node, "acpm-ipc-channel", &chan_id))
		return dev_err_probe(dev, -EINVAL, "missing acpm-ipc-channel\n");
	pmic->chan_id = chan_id;
	pmic->speedy_chan = chip->speedy_chan;
	pmic->dev = dev;

	config.dev = dev;
	config.driver_data = pmic;

	regs_np = of_get_child_by_name(dev->of_node, "regulators");
	for (i = 0; i < chip->num_regulators; i++) {
		const struct regulator_desc *desc = &chip->regulators[i];
		struct regulator_dev *rdev;

		if (regs_np && desc->of_match) {
			struct device_node *child;
			bool avail;

			child = of_get_child_by_name(regs_np, desc->of_match);
			avail = child && of_device_is_available(child);
			of_node_put(child);
			if (!avail)
				continue;
		}

		rdev = devm_regulator_register(dev, desc, &config);
		if (IS_ERR(rdev)) {
			of_node_put(regs_np);
			return dev_err_probe(dev, PTR_ERR(rdev),
					     "failed to register %s\n",
					     desc->name);
		}
	}
	of_node_put(regs_np);

	dev_info(dev, "%s regulators over ACPM channel %u (speedy %u)\n",
		 chip->name, pmic->chan_id, pmic->speedy_chan);

	return 0;
}

static const struct of_device_id s2mps19_acpm_match[] = {
	{ .compatible = "samsung,s2mps19-acpm-regulator", .data = &s2mps19_acpm_chip },
	{ .compatible = "samsung,s2mps22-acpm-regulator", .data = &s2mps22_acpm_chip },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mps19_acpm_match);

static struct platform_driver s2mps19_acpm_driver = {
	.driver = {
		.name = "s2mps19-acpm-regulator",
		.of_match_table = s2mps19_acpm_match,
	},
	.probe = s2mps19_acpm_probe,
};
module_platform_driver(s2mps19_acpm_driver);

MODULE_DESCRIPTION("S2MPS19 regulators over Exynos ACPM");
MODULE_LICENSE("GPL");
