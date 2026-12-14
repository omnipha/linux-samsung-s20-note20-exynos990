// SPDX-License-Identifier: GPL-2.0-only
/*
 * exynos990 ACPM/PMIC smoke test.
 *
 * READ-ONLY. Proves the AP -> mailbox -> APM(ACPM firmware) -> SPEEDY -> S2MPS19
 * path works end to end.
 */

#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>

#define S2MPS19_ACPM_CHAN	2	/* acpm-ipc-channel */
#define S2MPS19_TYPE_COMMON	0x00	/* COMMON sub-block (CHIPID at 0x00) */
#define S2MPS19_TYPE_PMIC	0x01	/* PMIC sub-block (INT1 at 0x00) */
#define S2MPS19_TYPE_RTC	0x02	/* RTC sub-block */
#define S2MPS19_SPEEDY_CHAN	0	/* main PMIC */
#define S2MPS22_SPEEDY_CHAN	1	/* sub PMIC */

/*
 * S2MPS19 PMIC register definitions.
 *
 * S2MPS19_REG_PMICID (0x00):
 * Over ACPM SPEEDY, COMMON sub-block (type 0x00) offset 0x00 is CHIPID,
 * whereas PMIC sub-block (type 0x01) offset 0x00 is PMIC_INT1.
 */
#define S2MPS19_REG_PMICID	0x00
#define S2MPS19_REG_PMIC_INT1	0x00
#define S2MPS19_REG_LDO2CTRL	0x47	/* vqmmc */
#define S2MPS19_REG_LDO15CTRL	0x54	/* vmmc */
#define S2MPS19_REG_RTC_WTSR_SMPL 0x01	/* WTSR_EN=bit6, SMPL_EN=bit7 */

struct pmic_dump_range {
	const char *label;
	u8 speedy;
	u8 type;
	u8 start;
	u8 count;
};

static const struct pmic_dump_range pmic_dump_ranges[] = {
	{ "s2mps19 common", S2MPS19_SPEEDY_CHAN, S2MPS19_TYPE_COMMON, 0x00, 16 },
	{ "s2mps19 rtc",    S2MPS19_SPEEDY_CHAN, S2MPS19_TYPE_RTC,    0x00, 32 },
	{ "s2mps19 ctrl",   S2MPS19_SPEEDY_CHAN, S2MPS19_TYPE_PMIC,   0x00, 32 },
	{ "s2mps19 buck",   S2MPS19_SPEEDY_CHAN, S2MPS19_TYPE_PMIC,   0x20, 38 },
	{ "s2mps19 ldo",    S2MPS19_SPEEDY_CHAN, S2MPS19_TYPE_PMIC,   0x46, 32 },
	{ "s2mps22 common", S2MPS22_SPEEDY_CHAN, S2MPS19_TYPE_COMMON, 0x00, 1 },
	{ "s2mps22 pmic0",  S2MPS22_SPEEDY_CHAN, S2MPS19_TYPE_PMIC,   0x00, 32 },
	{ "s2mps22 pmic1",  S2MPS22_SPEEDY_CHAN, S2MPS19_TYPE_PMIC,   0x20, 32 },
};

static ssize_t pmic_dump_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct acpm_handle *acpm = dev_get_drvdata(dev);
	int len = 0;
	size_t i;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!acpm)
		return -ENODEV;

	for (i = 0; i < ARRAY_SIZE(pmic_dump_ranges); i++) {
		const struct pmic_dump_range *r = &pmic_dump_ranges[i];
		u8 reg;

		for (reg = 0; reg < r->count; reg++) {
			u8 val = 0;
			int ret;

			if ((reg % 16) == 0)
				len += sysfs_emit_at(buf, len, "%s[%02x]:",
						     r->label, r->start + reg);

			ret = acpm->ops->pmic.read_reg(acpm,
						       S2MPS19_ACPM_CHAN,
						       r->type,
						       r->start + reg,
						       r->speedy, &val);
			if (ret)
				len += sysfs_emit_at(buf, len, " e%d", ret);
			else
				len += sysfs_emit_at(buf, len, " %02x", val);

			if ((reg % 16) == 15 || reg + 1 == r->count)
				len += sysfs_emit_at(buf, len, "\n");
		}
	}

	return len;
}

static DEVICE_ATTR(pmic_dump, 0400, pmic_dump_show, NULL);

static struct attribute *exynos990_pmic_attrs[] = {
	&dev_attr_pmic_dump.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos990_pmic);

static int exynos990_pmic_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct acpm_handle *acpm;
	u8 id = 0, int1 = 0, ldo2 = 0, ldo15 = 0, wtsr_smpl = 0;
	int ret;

	acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	if (IS_ERR(acpm))
		return dev_err_probe(dev, PTR_ERR(acpm), "ACPMTEST: no acpm handle\n");
	platform_set_drvdata(pdev, acpm);

	ret = acpm->ops->pmic.read_reg(acpm, S2MPS19_ACPM_CHAN, S2MPS19_TYPE_COMMON,
				       S2MPS19_REG_PMICID, S2MPS19_SPEEDY_CHAN, &id);
	if (ret) {
		dev_err(dev, "ACPMTEST: FAIL chipid read ret=%d\n", ret);
		return 0;	/* don't fail probe; non-fatal diagnostic */
	}

	ret = acpm->ops->pmic.read_reg(acpm, S2MPS19_ACPM_CHAN, S2MPS19_TYPE_PMIC,
				       S2MPS19_REG_PMIC_INT1, S2MPS19_SPEEDY_CHAN, &int1);
	if (ret)
		dev_err(dev, "ACPMTEST: FAIL int1 read ret=%d\n", ret);

	dev_info(dev, "ACPMTEST: OK chipid=0x%02x pmic_int1=0x%02x\n", id, int1);

	ret = acpm->ops->pmic.read_reg(acpm, S2MPS19_ACPM_CHAN, S2MPS19_TYPE_PMIC,
				       S2MPS19_REG_LDO2CTRL, S2MPS19_SPEEDY_CHAN, &ldo2);
	if (ret)
		dev_err(dev, "ACPMTEST: FAIL ldo2 read ret=%d\n", ret);

	ret = acpm->ops->pmic.read_reg(acpm, S2MPS19_ACPM_CHAN, S2MPS19_TYPE_PMIC,
				       S2MPS19_REG_LDO15CTRL, S2MPS19_SPEEDY_CHAN, &ldo15);
	if (ret)
		dev_err(dev, "ACPMTEST: FAIL ldo15 read ret=%d\n", ret);

	dev_info(dev, "ACPMTEST: LDO2(vqmmc)=0x%02x LDO15(vmmc)=0x%02x (en=bits7:6, 0xC0=on)\n",
		 ldo2, ldo15);

	ret = acpm->ops->pmic.read_reg(acpm, S2MPS19_ACPM_CHAN, S2MPS19_TYPE_RTC,
				       S2MPS19_REG_RTC_WTSR_SMPL,
				       S2MPS19_SPEEDY_CHAN, &wtsr_smpl);
	if (ret)
		dev_err(dev, "ACPMTEST: FAIL RTC WTSR_SMPL read ret=%d\n", ret);
	else
		dev_info(dev, "ACPMTEST: RTC WTSR_SMPL=0x%02x (WTSR_EN=bit6 SMPL_EN=bit7)\n",
			 wtsr_smpl);

	return 0;
}

static const struct of_device_id exynos990_pmic_probe_match[] = {
	{ .compatible = "samsung,exynos990-pmic-probe" },
	{}
};
MODULE_DEVICE_TABLE(of, exynos990_pmic_probe_match);

static struct platform_driver exynos990_pmic_probe_driver = {
	.probe	= exynos990_pmic_probe,
	.driver	= {
		.name		= "exynos990-pmic-probe",
		.of_match_table	= exynos990_pmic_probe_match,
		.dev_groups	= exynos990_pmic_groups,
	},
};
module_platform_driver(exynos990_pmic_probe_driver);

MODULE_DESCRIPTION("exynos990 ACPM PMIC smoke test");
MODULE_LICENSE("GPL");
