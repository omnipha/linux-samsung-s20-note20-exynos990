// SPDX-License-Identifier: GPL-2.0-only
/*
 * Boot-inert opt-in bringup probe for Exynos 990 CSIS4, CSIS_DMA2, and DCPHY4.
 * Acquires resources at probe without MMIO/regulator/PMU writes until root
 * writes to csis_optin.
 */

#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/sysfs.h>

#define CSIS_VERSION		0x0000
#define CSIS_CMN_CTRL		0x0004
#define CSIS_CMN_CTRL_SW_RESET	BIT(1)
#define CSIS_CLK_CTRL		0x0008
#define CSIS_PHY_STATUS		0x0700
#define CSIS_PHY_CMN_CTRL	0x0704

#define DMA_COMMON_OFF		0x0400
#define DMA_DATA_CTRL		(DMA_COMMON_OFF + 0x00)
#define DMA_CMN_CTRL		(DMA_COMMON_OFF + 0x14)

#define SYSREG_DMA2_MUX_OFF	0x041c
#define SYSREG_PHY_RESET_OFF	0x0500
#define SYSREG_CSIS4_PHY_BIT	BIT(2)

#define PMU_MIPI_PHY_ISO_OFF	0x0730
#define PMU_MIPI_PHY_ISO_BYPASS	BIT(0)

struct exynos990_csis_optin {
	struct device *dev;
	void __iomem *csis_base;
	void __iomem *phy_base;
	void __iomem *bias_base;
	void __iomem *dma_base;
	struct regmap *pmu;
	struct regmap *sysreg;
	struct clk_bulk_data *clks;
	int nr_clks;
	struct regulator *vdd_0p85;
	struct regulator *vdd_1p8;
	bool clks_on;
	bool phy_pwr_on;
	bool iso_set;
	u32 last_step;
};

static int csis_optin_enable_clks(struct exynos990_csis_optin *ctx)
{
	int ret;

	if (ctx->clks_on)
		return 0;

	ret = pm_runtime_resume_and_get(ctx->dev);
	if (ret < 0)
		return ret;

	ret = clk_bulk_prepare_enable(ctx->nr_clks, ctx->clks);
	if (ret) {
		pm_runtime_put_sync(ctx->dev);
		return ret;
	}

	ctx->clks_on = true;
	return 0;
}

static void csis_optin_disable_clks(struct exynos990_csis_optin *ctx)
{
	if (!ctx->clks_on)
		return;

	clk_bulk_disable_unprepare(ctx->nr_clks, ctx->clks);
	pm_runtime_put_sync(ctx->dev);
	ctx->clks_on = false;
}

static int csis_optin_enable_phy_pwr(struct exynos990_csis_optin *ctx)
{
	int ret;

	if (ctx->phy_pwr_on)
		return 0;

	/* Exynos 990 DCPHY power-on order: 0.85V -> 100us -> 1.8V. */
	ret = regulator_enable(ctx->vdd_0p85);
	if (ret)
		return ret;
	usleep_range(100, 150);

	ret = regulator_enable(ctx->vdd_1p8);
	if (ret) {
		regulator_disable(ctx->vdd_0p85);
		return ret;
	}
	usleep_range(100, 150);

	ctx->phy_pwr_on = true;
	return 0;
}

static void csis_optin_disable_phy_pwr(struct exynos990_csis_optin *ctx)
{
	if (!ctx->phy_pwr_on)
		return;

	regulator_disable(ctx->vdd_1p8);
	usleep_range(1000, 1100);
	regulator_disable(ctx->vdd_0p85);
	ctx->phy_pwr_on = false;
}

static void csis_optin_dump_regs(struct exynos990_csis_optin *ctx,
				 const char *tag)
{
	u32 ver = readl_relaxed(ctx->csis_base + CSIS_VERSION);
	u32 cmn = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
	u32 clk = readl_relaxed(ctx->csis_base + CSIS_CLK_CTRL);
	u32 physt = readl_relaxed(ctx->csis_base + CSIS_PHY_STATUS);
	u32 phycmn = readl_relaxed(ctx->csis_base + CSIS_PHY_CMN_CTRL);
	u32 dmadata = readl_relaxed(ctx->dma_base + DMA_DATA_CTRL);
	u32 dmacmn = readl_relaxed(ctx->dma_base + DMA_CMN_CTRL);
	u32 mux = 0, rst = 0;

	regmap_read(ctx->sysreg, SYSREG_DMA2_MUX_OFF, &mux);
	regmap_read(ctx->sysreg, SYSREG_PHY_RESET_OFF, &rst);

	dev_info(ctx->dev,
		 "%s: ver=0x%08x cmn=0x%08x clk=0x%08x phy_st=0x%08x phy_cmn=0x%08x dma_data=0x%08x dma_cmn=0x%08x mux=0x%08x rst=0x%08x\n",
		 tag, ver, cmn, clk, physt, phycmn, dmadata, dmacmn, mux, rst);
}

static int csis_optin_sw_reset(struct exynos990_csis_optin *ctx)
{
	u32 cmn;
	int retry = 10;

	cmn = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
	writel_relaxed(cmn | CSIS_CMN_CTRL_SW_RESET,
		       ctx->csis_base + CSIS_CMN_CTRL);

	while (--retry) {
		udelay(10);
		cmn = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
		if (!(cmn & CSIS_CMN_CTRL_SW_RESET))
			break;
	}

	if (!retry) {
		dev_err(ctx->dev, "CSIS4 SW_RESET timeout (cmn=0x%08x)\n", cmn);
		return -ETIMEDOUT;
	}

	csis_optin_dump_regs(ctx, "post_sw_reset");
	return 0;
}

static int csis_optin_phy_probe_regs(struct exynos990_csis_optin *ctx)
{
	u32 iso = 0, rst = 0;
	int ret;

	ret = csis_optin_enable_phy_pwr(ctx);
	if (ret)
		return ret;

	ret = regmap_read(ctx->pmu, PMU_MIPI_PHY_ISO_OFF, &iso);
	dev_info(ctx->dev, "PMU iso(0x730) before: ret=%d val=0x%08x\n",
		 ret, iso);

	ret = regmap_update_bits(ctx->pmu, PMU_MIPI_PHY_ISO_OFF,
				 PMU_MIPI_PHY_ISO_BYPASS,
				 PMU_MIPI_PHY_ISO_BYPASS);
	if (ret)
		return ret;
	ctx->iso_set = true;

	ret = regmap_read(ctx->pmu, PMU_MIPI_PHY_ISO_OFF, &iso);
	regmap_read(ctx->sysreg, SYSREG_PHY_RESET_OFF, &rst);
	dev_info(ctx->dev,
		 "PMU iso(0x730) after=0x%08x (ret=%d) sysreg_rst(0x500)=0x%08x\n",
		 iso, ret, rst);

	dev_info(ctx->dev,
		 "DCPHY4 BIAS=[%08x %08x %08x %08x] L0=[%08x %08x] L1=[%08x %08x]\n",
		 readl_relaxed(ctx->bias_base + 0x00),
		 readl_relaxed(ctx->bias_base + 0x04),
		 readl_relaxed(ctx->bias_base + 0x08),
		 readl_relaxed(ctx->bias_base + 0x10),
		 readl_relaxed(ctx->phy_base + 0x100),
		 readl_relaxed(ctx->phy_base + 0x130),
		 readl_relaxed(ctx->phy_base + 0x200),
		 readl_relaxed(ctx->phy_base + 0x230));

	return 0;
}

static int csis_optin_phy_cphy_init(struct exynos990_csis_optin *ctx)
{
	int i, ret;
	u32 rst = 0;

	/* Assert CSIS4 PHY reset bit in SYSREG_ISPPRE_RESET before programming. */
	ret = regmap_update_bits(ctx->sysreg, SYSREG_PHY_RESET_OFF,
				 SYSREG_CSIS4_PHY_BIT, 0);
	if (ret)
		return ret;

	for (i = 0; i <= 2; i++)
		writel_relaxed(0x00000000, ctx->phy_base + 0x100 + i * 0x100);
	usleep_range(200, 250);

	writel_relaxed(0x00000010, ctx->bias_base + 0x0000);
	writel_relaxed(0x00000110, ctx->bias_base + 0x0004);
	writel_relaxed(0x00003223, ctx->bias_base + 0x0008);
	writel_relaxed(0x00000040, ctx->bias_base + 0x0010);

	for (i = 0; i <= 2; i++) {
		void __iomem *lane = ctx->phy_base + i * 0x100;

		writel_relaxed(0x00001450, lane + 0x0104);
		writel_relaxed(0x00000009, lane + 0x0108);
		writel_relaxed(0x000082c8, lane + 0x010c);
		writel_relaxed(0x00000001, lane + 0x0110);
		writel_relaxed(0x00008680, lane + 0x0114);
		writel_relaxed(0x00004000, lane + 0x0118);
		writel_relaxed(0x00000200, lane + 0x011c);
		writel_relaxed(0x00000638, lane + 0x0120);
		writel_relaxed(0x00000040, lane + 0x0124);
		/* Settle = 0x12, settle_clk_sel = 0 (>= 500 Msps C-PHY). */
		writel_relaxed(0x00000012, lane + 0x0130);
		writel_relaxed(0x00000032, lane + 0x0134);
		writel_relaxed(0x00000000, lane + 0x0140);
		writel_relaxed(0x00001503, lane + 0x0164);
		writel_relaxed(0x00000033, lane + 0x0168);
		writel_relaxed(0x00000001, lane + 0x0100);
	}

	ret = regmap_update_bits(ctx->sysreg, SYSREG_PHY_RESET_OFF,
				 SYSREG_CSIS4_PHY_BIT, SYSREG_CSIS4_PHY_BIT);
	if (ret)
		return ret;
	usleep_range(200, 250);

	regmap_read(ctx->sysreg, SYSREG_PHY_RESET_OFF, &rst);
	dev_info(ctx->dev,
		 "DCPHY4 C-PHY init done: sysreg_rst=0x%08x phy_st=0x%08x L0_gnr=0x%08x L0_t0=0x%08x\n",
		 rst, readl_relaxed(ctx->csis_base + CSIS_PHY_STATUS),
		 readl_relaxed(ctx->phy_base + 0x100),
		 readl_relaxed(ctx->phy_base + 0x130));
	return 0;
}

static void csis_optin_teardown(struct exynos990_csis_optin *ctx)
{
	if (ctx->iso_set) {
		regmap_update_bits(ctx->pmu, PMU_MIPI_PHY_ISO_OFF,
				   PMU_MIPI_PHY_ISO_BYPASS, 0);
		ctx->iso_set = false;
	}
	csis_optin_disable_phy_pwr(ctx);
	csis_optin_disable_clks(ctx);
}

static ssize_t csis_optin_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);

	return sysfs_emit(buf, "step=%u clks=%d phy_pwr=%d iso=%d\n",
			  ctx->last_step, ctx->clks_on, ctx->phy_pwr_on,
			  ctx->iso_set);
}

static ssize_t csis_optin_store(struct device *dev,
				struct device_attribute *attr, const char *buf,
				size_t count)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);
	unsigned int step;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (kstrtouint(buf, 0, &step) || step > 4)
		return -EINVAL;

	if (step == 0) {
		csis_optin_teardown(ctx);
		ctx->last_step = 0;
		return count;
	}

	ret = csis_optin_enable_clks(ctx);
	if (ret)
		return ret;

	if (step == 1) {
		csis_optin_dump_regs(ctx, "step1");
	} else if (step == 2) {
		ret = csis_optin_sw_reset(ctx);
	} else if (step == 3) {
		ret = csis_optin_phy_probe_regs(ctx);
	} else if (step == 4) {
		if (!ctx->phy_pwr_on) {
			ret = csis_optin_phy_probe_regs(ctx);
			if (ret)
				return ret;
		}
		ret = csis_optin_phy_cphy_init(ctx);
	}

	if (ret)
		return ret;

	ctx->last_step = step;
	return count;
}

static DEVICE_ATTR_RW(csis_optin);

static struct attribute *exynos990_csis_optin_attrs[] = {
	&dev_attr_csis_optin.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos990_csis_optin);

static int exynos990_csis_optin_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos990_csis_optin *ctx;
	int ret;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	ctx->dev = dev;

	ctx->csis_base = devm_platform_ioremap_resource_byname(pdev, "csis");
	if (IS_ERR(ctx->csis_base))
		return PTR_ERR(ctx->csis_base);

	ctx->phy_base = devm_platform_ioremap_resource_byname(pdev, "phy");
	if (IS_ERR(ctx->phy_base))
		return PTR_ERR(ctx->phy_base);

	ctx->bias_base = devm_platform_ioremap_resource_byname(pdev, "bias");
	if (IS_ERR(ctx->bias_base))
		return PTR_ERR(ctx->bias_base);

	ctx->dma_base = devm_platform_ioremap_resource_byname(pdev, "dma");
	if (IS_ERR(ctx->dma_base))
		return PTR_ERR(ctx->dma_base);

	ctx->pmu = syscon_regmap_lookup_by_phandle(dev->of_node,
						   "samsung,pmu-syscon");
	if (IS_ERR(ctx->pmu))
		return dev_err_probe(dev, PTR_ERR(ctx->pmu),
				     "failed to lookup pmu syscon\n");

	ctx->sysreg = syscon_regmap_lookup_by_phandle(dev->of_node,
						      "samsung,sysreg-csis");
	if (IS_ERR(ctx->sysreg))
		return dev_err_probe(dev, PTR_ERR(ctx->sysreg),
				     "failed to lookup sysreg-csis\n");

	ctx->vdd_0p85 = devm_regulator_get(dev, "vdd-0p85");
	if (IS_ERR(ctx->vdd_0p85))
		return dev_err_probe(dev, PTR_ERR(ctx->vdd_0p85),
				     "failed to get vdd-0p85\n");

	ctx->vdd_1p8 = devm_regulator_get(dev, "vdd-1p8");
	if (IS_ERR(ctx->vdd_1p8))
		return dev_err_probe(dev, PTR_ERR(ctx->vdd_1p8),
				     "failed to get vdd-1p8\n");

	ret = devm_clk_bulk_get_all(dev, &ctx->clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get clocks\n");
	ctx->nr_clks = ret;

	platform_set_drvdata(pdev, ctx);
	pm_runtime_enable(dev);

	dev_info(dev, "CSIS4/DCPHY4 boot-inert opt-in ready (%d clocks)\n",
		 ctx->nr_clks);
	return 0;
}

static void exynos990_csis_optin_remove(struct platform_device *pdev)
{
	struct exynos990_csis_optin *ctx = platform_get_drvdata(pdev);

	csis_optin_teardown(ctx);
	pm_runtime_disable(&pdev->dev);
}

static const struct of_device_id exynos990_csis_optin_of_match[] = {
	{ .compatible = "samsung,exynos990-csis-optin" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos990_csis_optin_of_match);

static struct platform_driver exynos990_csis_optin_driver = {
	.probe = exynos990_csis_optin_probe,
	.remove = exynos990_csis_optin_remove,
	.driver = {
		.name = "exynos990-csis-optin",
		.of_match_table = exynos990_csis_optin_of_match,
		.dev_groups = exynos990_csis_optin_groups,
	},
};
module_platform_driver(exynos990_csis_optin_driver);

MODULE_DESCRIPTION("Exynos 990 CSIS4/DCPHY4 boot-inert opt-in bringup probe");
MODULE_LICENSE("GPL");
