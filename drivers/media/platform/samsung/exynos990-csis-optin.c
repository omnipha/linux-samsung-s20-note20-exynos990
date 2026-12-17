// SPDX-License-Identifier: GPL-2.0-only
/*
 * Boot-inert opt-in bringup probe for Exynos 990 CSIS4, CSIS_DMA2, and DCPHY4.
 * Acquires resources at probe without MMIO/regulator/PMU writes until root
 * writes to csis_optin.
 */

#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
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
#define CSIS_CMN_PHY_SEL	BIT(21)
#define CSIS_CMN_QCHANNEL_EN	BIT(20)
#define CSIS_CMN_LANE_SHIFT	8
#define CSIS_CMN_SW_RESET	BIT(1)
#define CSIS_CMN_CSI_EN		BIT(0)
#define CSIS_CLK_CTRL		0x0008
#define CSIS_UPD_SDW		0x000c
#define CSIS_INT_MSK0		0x0010
#define CSIS_INT_SRC0		0x0014
#define CSIS_INT_MSK1		0x0018
#define CSIS_INT_SRC1		0x001c
#define CSIS_FS_INT_MSK		0x0020
#define CSIS_FS_INT_SRC		0x0024
#define CSIS_FE_INT_MSK		0x0028
#define CSIS_FE_INT_SRC		0x002c
#define CSIS_ISP_CONFIG_CH0	0x0040
#define CSIS_ISP_RESOL_CH0	0x0044
#define CSIS_SDW_CONFIG_CH0	0x0240
#define CSIS_SDW_RESOL_CH0	0x0244
#define CSIS_FRM_CNT_CH0	0x0500
#define CSIS_DBG_OPTION_SUITE	0x0690
#define CSIS_PACKED_PIXEL_MODE	BIT(23)
#define CSIS_PHY_STATUS		0x0700
#define CSIS_PHY_CMN_CTRL	0x0704

#define CSIS_IRQ_MASK0_VAL	0x00fff07fU
#define CSIS_IRQ_MASK1_VAL	0x0000007fU

#define DMA_VC0_CTRL		0x0000
#define DMA_VC0_FMT		0x0004
#define DMA_VC0_ADDR1		0x0010
#define DMA_VC0_ACT_CTRL	0x0090
#define DMA_VC0_RESOL		0x00a4
#define DMA_VC0_FCNTSEQ		0x00b0
#define DMA_VC0_FRO_FRM		0x00b8

#define DMA_COMMON_OFF		0x0400
#define DMA_DATA_CTRL		(DMA_COMMON_OFF + 0x00)
#define DMA_INT_MASK		(DMA_COMMON_OFF + 0x04)
#define DMA_INT_SRC		(DMA_COMMON_OFF + 0x08)
#define DMA_CMN_CTRL		(DMA_COMMON_OFF + 0x14)
#define DMA_ERR_CODE		(DMA_COMMON_OFF + 0x18)
#define DMA_OTF_FORMAT		(DMA_COMMON_OFF + 0x1c)
#define CSIS_DMA_IRQ_MASK_VAL	0x00f11ff0U

#define DMA_TOP_CTRL		0x0008
#define DMA_TOP_IP_PROCESSING	BIT(1)
#define DMA_TOP_SW_RESET	BIT(0)
#define DMA_TOP_TP_ON		0x0020
#define DMA_TOP_TP_CTRL		0x0024
#define DMA_TOP_TP_SIZE		0x0028

#define SYSMMU_CTRL		0x0000
#define SYSMMU_VERSION		0x0034

#define SYSREG_DMA2_MUX_OFF	0x041c
#define SYSREG_PHY_RESET_OFF	0x0500
#define SYSREG_CSIS4_PHY_BIT	BIT(2)

#define PMU_MIPI_PHY_ISO_OFF	0x0730
#define PMU_MIPI_PHY_ISO_BYPASS	BIT(0)

#define DEFAULT_WIDTH		992U
#define DEFAULT_HEIGHT		744U

struct exynos990_csis_optin {
	struct device *dev;
	void __iomem *csis_base;
	void __iomem *phy_base;
	void __iomem *bias_base;
	void __iomem *dma_base;
	void __iomem *dma_top_base;
	void __iomem *sysmmu0_base;
	void __iomem *sysmmu1_base;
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

	u32 width;
	u32 height;
	bool pack10;
	u32 settle;

	void *dma_cpu;
	dma_addr_t dma_handle;
	size_t dma_size;
	size_t frame_bytes;

	atomic_t csis_fs_cnt;
	atomic_t csis_fe_cnt;
	atomic_t csis_err_cnt;
	atomic_t dma_fs_cnt;
	atomic_t dma_fe_cnt;
	atomic_t dma_err_cnt;
	atomic_t dma_abort_cnt;
	u32 last_int_src0;
	u32 last_int_src1;
	u32 last_dma_int_src;
	u32 last_dma_err_code;
};

static size_t csis_optin_calc_frame_bytes(u32 width, u32 height, bool pack10)
{
	size_t stride;

	if (pack10)
		stride = ALIGN((size_t)width * 10 / 8, 16);
	else
		stride = (size_t)width * 2;

	return stride * height;
}

static void csis_optin_free_buf(struct exynos990_csis_optin *ctx)
{
	if (!ctx->dma_cpu)
		return;

	dma_free_coherent(ctx->dev, ctx->dma_size, ctx->dma_cpu,
			  ctx->dma_handle);
	ctx->dma_cpu = NULL;
	ctx->dma_handle = 0;
	ctx->dma_size = 0;
	ctx->frame_bytes = 0;
}

static int csis_optin_ensure_buf(struct exynos990_csis_optin *ctx)
{
	size_t needed = csis_optin_calc_frame_bytes(ctx->width, ctx->height,
						    ctx->pack10);
	size_t alloc_sz = PAGE_ALIGN(needed);
	void *cpu;
	dma_addr_t handle;

	if (ctx->dma_cpu && ctx->dma_size >= alloc_sz) {
		ctx->frame_bytes = needed;
		memset(ctx->dma_cpu, 0xaa, needed);
		wmb();
		return 0;
	}

	csis_optin_free_buf(ctx);

	cpu = dma_alloc_coherent(ctx->dev, alloc_sz, &handle, GFP_KERNEL);
	if (!cpu)
		return -ENOMEM;

	if (handle > U32_MAX) {
		dma_free_coherent(ctx->dev, alloc_sz, cpu, handle);
		dev_err(ctx->dev, "DMA handle %pad exceeds 32-bit range\n",
			&handle);
		return -EOVERFLOW;
	}

	ctx->dma_cpu = cpu;
	ctx->dma_handle = handle;
	ctx->dma_size = alloc_sz;
	ctx->frame_bytes = needed;
	memset(ctx->dma_cpu, 0xaa, needed);
	wmb();

	dev_info(ctx->dev, "allocated %zu B DMA buffer at %pad (frame %zu B)\n",
		 alloc_sz, &handle, needed);
	return 0;
}

static void csis_optin_reset_irqs(struct exynos990_csis_optin *ctx)
{
	atomic_set(&ctx->csis_fs_cnt, 0);
	atomic_set(&ctx->csis_fe_cnt, 0);
	atomic_set(&ctx->csis_err_cnt, 0);
	atomic_set(&ctx->dma_fs_cnt, 0);
	atomic_set(&ctx->dma_fe_cnt, 0);
	atomic_set(&ctx->dma_err_cnt, 0);
	atomic_set(&ctx->dma_abort_cnt, 0);
	ctx->last_int_src0 = 0;
	ctx->last_int_src1 = 0;
	ctx->last_dma_int_src = 0;
	ctx->last_dma_err_code = 0;
}

static irqreturn_t csis_optin_csis_isr(int irq, void *data)
{
	struct exynos990_csis_optin *ctx = data;
	u32 src0, src1, fs, fe;

	if (!ctx->clks_on)
		return IRQ_NONE;

	src0 = readl_relaxed(ctx->csis_base + CSIS_INT_SRC0);
	src1 = readl_relaxed(ctx->csis_base + CSIS_INT_SRC1);
	fs = readl_relaxed(ctx->csis_base + CSIS_FS_INT_SRC);
	fe = readl_relaxed(ctx->csis_base + CSIS_FE_INT_SRC);

	if (!src0 && !src1 && !fs && !fe)
		return IRQ_NONE;

	writel_relaxed(src0, ctx->csis_base + CSIS_INT_SRC0);
	writel_relaxed(src1, ctx->csis_base + CSIS_INT_SRC1);
	writel_relaxed(fs, ctx->csis_base + CSIS_FS_INT_SRC);
	writel_relaxed(fe, ctx->csis_base + CSIS_FE_INT_SRC);

	ctx->last_int_src0 = src0;
	ctx->last_int_src1 = src1;

	if (fs & 0x1 || (src1 & BIT(2)))
		atomic_inc(&ctx->csis_fs_cnt);
	if (fe & 0x1 || (src1 & BIT(1)))
		atomic_inc(&ctx->csis_fe_cnt);
	if (src0 || (src1 & ~0x7U))
		atomic_inc(&ctx->csis_err_cnt);

	return IRQ_HANDLED;
}

static irqreturn_t csis_optin_dma_isr(int irq, void *data)
{
	struct exynos990_csis_optin *ctx = data;
	u32 src;

	if (!ctx->clks_on)
		return IRQ_NONE;

	src = readl_relaxed(ctx->dma_base + DMA_INT_SRC);
	if (!src)
		return IRQ_NONE;

	writel_relaxed(src, ctx->dma_base + DMA_INT_SRC);
	ctx->last_dma_int_src = src;

	if (src & BIT(4))
		atomic_inc(&ctx->dma_fs_cnt);
	if (src & BIT(8))
		atomic_inc(&ctx->dma_fe_cnt);
	if (src & BIT(16))
		atomic_inc(&ctx->dma_abort_cnt);
	if (src & (BIT(12) | GENMASK(27, 20))) {
		ctx->last_dma_err_code =
			readl_relaxed(ctx->dma_base + DMA_ERR_CODE);
		atomic_inc(&ctx->dma_err_cnt);
	}

	return IRQ_HANDLED;
}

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
	u32 frm = readl_relaxed(ctx->csis_base + CSIS_FRM_CNT_CH0);
	u32 dmadata = readl_relaxed(ctx->dma_base + DMA_DATA_CTRL);
	u32 dmacmn = readl_relaxed(ctx->dma_base + DMA_CMN_CTRL);
	u32 dmaact = readl_relaxed(ctx->dma_base + DMA_VC0_ACT_CTRL);
	u32 dmaerr = readl_relaxed(ctx->dma_base + DMA_ERR_CODE);
	u32 dmatop = readl_relaxed(ctx->dma_top_base + DMA_TOP_CTRL);
	u32 mmu0c = readl_relaxed(ctx->sysmmu0_base + SYSMMU_CTRL);
	u32 mmu0v = readl_relaxed(ctx->sysmmu0_base + SYSMMU_VERSION);
	u32 mmu1c = readl_relaxed(ctx->sysmmu1_base + SYSMMU_CTRL);
	u32 mmu1v = readl_relaxed(ctx->sysmmu1_base + SYSMMU_VERSION);
	u32 src0 = readl_relaxed(ctx->csis_base + CSIS_INT_SRC0);
	u32 src1 = readl_relaxed(ctx->csis_base + CSIS_INT_SRC1);
	u32 fssrc = readl_relaxed(ctx->csis_base + CSIS_FS_INT_SRC);
	u32 fesrc = readl_relaxed(ctx->csis_base + CSIS_FE_INT_SRC);
	u32 dmasrc = readl_relaxed(ctx->dma_base + DMA_INT_SRC);
	u32 mux = 0, rst = 0;
	u32 physt_and = physt, physt_or = physt, physt_chg = 0;

	regmap_read(ctx->sysreg, SYSREG_DMA2_MUX_OFF, &mux);
	regmap_read(ctx->sysreg, SYSREG_PHY_RESET_OFF, &rst);

	if (!strcmp(tag, "step7")) {
		int i;

		for (i = 0; i < 200; i++) {
			u32 s = readl_relaxed(ctx->csis_base + CSIS_PHY_STATUS);

			physt_and &= s;
			physt_or |= s;
			if (s != physt)
				physt_chg++;
			usleep_range(80, 110);
		}
		dev_info(ctx->dev,
			 "%s_phy: st_and=0x%08x st_or=0x%08x chg=%u/200 bias=[%08x %08x %08x %08x] gnr=[%08x %08x %08x] t0=[%08x %08x %08x]\n",
			 tag, physt_and, physt_or, physt_chg,
			 readl_relaxed(ctx->bias_base + 0x00),
			 readl_relaxed(ctx->bias_base + 0x04),
			 readl_relaxed(ctx->bias_base + 0x08),
			 readl_relaxed(ctx->bias_base + 0x10),
			 readl_relaxed(ctx->phy_base + 0x100),
			 readl_relaxed(ctx->phy_base + 0x200),
			 readl_relaxed(ctx->phy_base + 0x300),
			 readl_relaxed(ctx->phy_base + 0x130),
			 readl_relaxed(ctx->phy_base + 0x230),
			 readl_relaxed(ctx->phy_base + 0x330));
	}

	dev_info(ctx->dev,
		 "%s: ver=0x%08x cmn=0x%08x clk=0x%08x phy_st=0x%08x phy_cmn=0x%08x src=[%08x %08x fs=%08x fe=%08x] frm=%u dma_top=0x%08x dma_data=0x%08x dma_cmn=0x%08x dma_act=0x%08x dma_src=0x%08x dma_err=0x%08x mux=0x%08x rst=0x%08x mmu0=(0x%x,v0x%x) mmu1=(0x%x,v0x%x)\n",
		 tag, ver, cmn, clk, physt, phycmn, src0, src1, fssrc, fesrc,
		 frm, dmatop, dmadata, dmacmn, dmaact, dmasrc, dmaerr, mux,
		 rst, mmu0c, mmu0v, mmu1c, mmu1v);
}

static int csis_optin_sw_reset(struct exynos990_csis_optin *ctx)
{
	u32 cmn;
	int retry = 10;

	cmn = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
	writel_relaxed(cmn | CSIS_CMN_SW_RESET,
		       ctx->csis_base + CSIS_CMN_CTRL);

	while (--retry) {
		udelay(10);
		cmn = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
		if (!(cmn & CSIS_CMN_SW_RESET))
			break;
	}

	if (!retry) {
		dev_err(ctx->dev, "CSIS4 SW_RESET timeout (cmn=0x%08x)\n", cmn);
		return -ETIMEDOUT;
	}

	csis_optin_dump_regs(ctx, "post_sw_reset");
	return 0;
}

static int csis_optin_dma_common_init(struct exynos990_csis_optin *ctx)
{
	int retry = 10;
	u32 val;

	val = readl_relaxed(ctx->dma_top_base + DMA_TOP_CTRL);
	writel_relaxed(val | DMA_TOP_SW_RESET,
		       ctx->dma_top_base + DMA_TOP_CTRL);
	while (--retry) {
		udelay(10);
		if (!(readl_relaxed(ctx->dma_top_base + DMA_TOP_CTRL) &
		      DMA_TOP_SW_RESET))
			break;
	}
	if (!retry)
		dev_warn(ctx->dev, "CSIS_DMA_TOP SW_RESET timeout\n");

	writel_relaxed(DMA_TOP_IP_PROCESSING, ctx->dma_top_base + DMA_TOP_CTRL);
	return 0;
}

static void csis_optin_dma2_reset(struct exynos990_csis_optin *ctx)
{
	writel_relaxed(0, ctx->dma_base + DMA_VC0_CTRL);
	writel_relaxed(0, ctx->dma_base + DMA_VC0_FCNTSEQ);
	writel_relaxed(0, ctx->dma_base + DMA_VC0_FRO_FRM);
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
		/* Settle from csis_settle (default 7 for 2639 Msps C-PHY), settle_clk_sel = 0. */
		writel_relaxed(ctx->settle & 0xffU, lane + 0x0130);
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

static void csis_optin_arm_dma2(struct exynos990_csis_optin *ctx)
{
	u32 fmt = BIT(6) | (ctx->pack10 ? 0x4U : 0x6U);

	csis_optin_dma2_reset(ctx);
	writel_relaxed(0x0, ctx->dma_base + DMA_OTF_FORMAT);
	writel_relaxed(0x0, ctx->dma_base + DMA_DATA_CTRL);
	writel_relaxed(fmt, ctx->dma_base + DMA_VC0_FMT);
	writel_relaxed(ctx->width, ctx->dma_base + DMA_VC0_RESOL);
	writel_relaxed((u32)ctx->dma_handle, ctx->dma_base + DMA_VC0_ADDR1);
	writel_relaxed(0x1, ctx->dma_base + DMA_VC0_FCNTSEQ);
	writel_relaxed(CSIS_DMA_IRQ_MASK_VAL,
		       ctx->dma_base + DMA_INT_MASK);
	writel_relaxed(BIT(0) | BIT(1), ctx->dma_base + DMA_VC0_CTRL);
}

static int csis_optin_step5_dma_pattern(struct exynos990_csis_optin *ctx)
{
	int ret;
	const u8 *b;

	ret = csis_optin_ensure_buf(ctx);
	if (ret)
		return ret;

	csis_optin_reset_irqs(ctx);
	csis_optin_dma_common_init(ctx);
	regmap_write(ctx->sysreg, SYSREG_DMA2_MUX_OFF, 4);
	csis_optin_arm_dma2(ctx);

	writel_relaxed((0x80U << 16) | (70U << 8) | 0x40U,
		       ctx->dma_top_base + DMA_TOP_TP_CTRL);
	writel_relaxed((ctx->height << 16) | ctx->width,
		       ctx->dma_top_base + DMA_TOP_TP_SIZE);
	writel_relaxed(BIT(31) | BIT(30) | 100000U,
		       ctx->dma_top_base + DMA_TOP_TP_ON);

	msleep(60);
	writel_relaxed(0, ctx->dma_top_base + DMA_TOP_TP_ON);
	rmb();

	b = ctx->dma_cpu;
	dev_info(ctx->dev,
		 "step5 pattern: dma_fs=%d dma_fe=%d dma_err=%d src=0x%08x err=0x%08x act=0x%08x bytes[0..7]=%8ph\n",
		 atomic_read(&ctx->dma_fs_cnt), atomic_read(&ctx->dma_fe_cnt),
		 atomic_read(&ctx->dma_err_cnt), ctx->last_dma_int_src,
		 ctx->last_dma_err_code,
		 readl_relaxed(ctx->dma_base + DMA_VC0_ACT_CTRL), b);
	csis_optin_dump_regs(ctx, "step5");
	return 0;
}

static int csis_optin_step6_arm_rx(struct exynos990_csis_optin *ctx)
{
	int ret;
	u32 val;

	if (!ctx->phy_pwr_on) {
		ret = csis_optin_phy_probe_regs(ctx);
		if (ret)
			return ret;
	}
	ret = csis_optin_phy_cphy_init(ctx);
	if (ret)
		return ret;

	ret = csis_optin_ensure_buf(ctx);
	if (ret)
		return ret;

	csis_optin_reset_irqs(ctx);

	ret = csis_optin_sw_reset(ctx);
	if (ret)
		return ret;

	csis_optin_dma_common_init(ctx);

	/* CSIS4: C-PHY, 3 lanes (zero-based = 2), preserve DESKEW_LEVEL=2, Q-channel off while active. */
	writel_relaxed(CSIS_CMN_PHY_SEL | (2U << 13) | (2U << CSIS_CMN_LANE_SHIFT),
		       ctx->csis_base + CSIS_CMN_CTRL);

	val = readl_relaxed(ctx->csis_base + CSIS_DBG_OPTION_SUITE);
	writel_relaxed(val | CSIS_PACKED_PIXEL_MODE,
		       ctx->csis_base + CSIS_DBG_OPTION_SUITE);

	/* CH0: VC=0, RAW10 (0x2b), QUAD pixel mode (2). */
	writel_relaxed((2U << 12) | (0x2bU << 2),
		       ctx->csis_base + CSIS_ISP_CONFIG_CH0);
	writel_relaxed((ctx->height << 16) | ctx->width,
		       ctx->csis_base + CSIS_ISP_RESOL_CH0);

	writel_relaxed(CSIS_IRQ_MASK0_VAL, ctx->csis_base + CSIS_INT_MSK0);
	writel_relaxed(CSIS_IRQ_MASK1_VAL, ctx->csis_base + CSIS_INT_MSK1);
	writel_relaxed(0xf, ctx->csis_base + CSIS_FS_INT_MSK);
	writel_relaxed(0xf, ctx->csis_base + CSIS_FE_INT_MSK);

	/* Route CSIS4 -> CSIS_DMA2 and arm DMA2. */
	regmap_write(ctx->sysreg, SYSREG_DMA2_MUX_OFF, 4);
	csis_optin_arm_dma2(ctx);

	/* Latch shadow and enable PHY lanes + clock + CSIS4. */
	writel_relaxed(0xf, ctx->csis_base + CSIS_UPD_SDW);
	writel_relaxed((0xfU << 1) | BIT(0),
		       ctx->csis_base + CSIS_PHY_CMN_CTRL);
	val = readl_relaxed(ctx->csis_base + CSIS_CMN_CTRL);
	writel_relaxed(val | CSIS_CMN_CSI_EN, ctx->csis_base + CSIS_CMN_CTRL);

	csis_optin_dump_regs(ctx, "step6_armed");
	return 0;
}

static void csis_optin_teardown(struct exynos990_csis_optin *ctx)
{
	if (ctx->clks_on) {
		writel_relaxed(0, ctx->dma_top_base + DMA_TOP_TP_ON);
		writel_relaxed(0, ctx->dma_base + DMA_INT_MASK);
		csis_optin_dma2_reset(ctx);
		writel_relaxed(0, ctx->dma_top_base + DMA_TOP_CTRL);
		regmap_write(ctx->sysreg, SYSREG_DMA2_MUX_OFF, 0xffffffffU);

		writel_relaxed(0, ctx->csis_base + CSIS_INT_MSK0);
		writel_relaxed(0, ctx->csis_base + CSIS_INT_MSK1);
		writel_relaxed(0, ctx->csis_base + CSIS_PHY_CMN_CTRL);
		writel_relaxed(CSIS_CMN_QCHANNEL_EN,
			       ctx->csis_base + CSIS_CMN_CTRL);
	}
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
	int ret = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (kstrtouint(buf, 0, &step) || step > 7)
		return -EINVAL;

	if (step == 0) {
		csis_optin_teardown(ctx);
		ctx->last_step = 0;
		return count;
	}

	ret = csis_optin_enable_clks(ctx);
	if (ret)
		return ret;

	switch (step) {
	case 1:
		csis_optin_dump_regs(ctx, "step1");
		break;
	case 2:
		ret = csis_optin_sw_reset(ctx);
		break;
	case 3:
		ret = csis_optin_phy_probe_regs(ctx);
		break;
	case 4:
		if (!ctx->phy_pwr_on) {
			ret = csis_optin_phy_probe_regs(ctx);
			if (ret)
				return ret;
		}
		ret = csis_optin_phy_cphy_init(ctx);
		break;
	case 5:
		ret = csis_optin_step5_dma_pattern(ctx);
		break;
	case 6:
		ret = csis_optin_step6_arm_rx(ctx);
		break;
	case 7:
		csis_optin_dump_regs(ctx, "step7");
		break;
	}

	if (ret)
		return ret;

	ctx->last_step = step;
	return count;
}
static DEVICE_ATTR_RW(csis_optin);

static ssize_t csis_geom_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u %u %u\n", ctx->width, ctx->height,
			  ctx->pack10 ? 1U : 0U);
}

static ssize_t csis_geom_store(struct device *dev,
			       struct device_attribute *attr, const char *buf,
			       size_t count)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);
	u32 w, h, p;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (sscanf(buf, "%u %u %u", &w, &h, &p) != 3)
		return -EINVAL;
	if (!w || !h || w > 12000 || h > 9000 || p > 1)
		return -EINVAL;
	if (csis_optin_calc_frame_bytes(w, h, p) > (SZ_4M))
		return -EINVAL;

	ctx->width = w;
	ctx->height = h;
	ctx->pack10 = !!p;
	return count;
}
static DEVICE_ATTR_RW(csis_geom);

static ssize_t csis_settle_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", ctx->settle);
}

static ssize_t csis_settle_store(struct device *dev,
				 struct device_attribute *attr, const char *buf,
				 size_t count)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);
	u32 val;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (kstrtou32(buf, 0, &val) || val > 255U)
		return -EINVAL;

	ctx->settle = val;
	return count;
}
static DEVICE_ATTR_RW(csis_settle);

static ssize_t csis_status_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);
	u32 frm = 0, physt = 0, act = 0, non_aa = 0;
	const u8 *p = ctx->dma_cpu;
	size_t i, sample_len = min_t(size_t, ctx->frame_bytes, 4096);

	if (ctx->clks_on) {
		frm = readl_relaxed(ctx->csis_base + CSIS_FRM_CNT_CH0);
		physt = readl_relaxed(ctx->csis_base + CSIS_PHY_STATUS);
		act = readl_relaxed(ctx->dma_base + DMA_VC0_ACT_CTRL);
	}
	if (p) {
		rmb();
		for (i = 0; i < sample_len; i++) {
			if (p[i] != 0xaa)
				non_aa++;
		}
	}

	return sysfs_emit(buf,
			  "step=%u geom=%ux%u pack=%u dma_addr=%pad frame_bytes=%zu non_aa_head=%u\n"
			  "csis_fs=%d csis_fe=%d csis_err=%d src0=0x%08x src1=0x%08x frm_cnt=%u phy_st=0x%08x\n"
			  "dma_fs=%d dma_fe=%d dma_err=%d dma_abort=%d dma_src=0x%08x dma_err_code=0x%08x dma_act=0x%08x\n",
			  ctx->last_step, ctx->width, ctx->height,
			  ctx->pack10 ? 1U : 0U, &ctx->dma_handle,
			  ctx->frame_bytes, non_aa,
			  atomic_read(&ctx->csis_fs_cnt),
			  atomic_read(&ctx->csis_fe_cnt),
			  atomic_read(&ctx->csis_err_cnt),
			  ctx->last_int_src0, ctx->last_int_src1, frm, physt,
			  atomic_read(&ctx->dma_fs_cnt),
			  atomic_read(&ctx->dma_fe_cnt),
			  atomic_read(&ctx->dma_err_cnt),
			  atomic_read(&ctx->dma_abort_cnt),
			  ctx->last_dma_int_src, ctx->last_dma_err_code, act);
}
static DEVICE_ATTR_RO(csis_status);

static ssize_t frame_buf_read(struct file *filp, struct kobject *kobj,
			      const struct bin_attribute *attr, char *buf,
			      loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct exynos990_csis_optin *ctx = dev_get_drvdata(dev);

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (!ctx->dma_cpu || off < 0 || off >= ctx->frame_bytes)
		return 0;

	if (count > ctx->frame_bytes - off)
		count = ctx->frame_bytes - off;

	rmb();
	memcpy(buf, (const u8 *)ctx->dma_cpu + off, count);
	return count;
}
static BIN_ATTR_RO(frame_buf, SZ_4M);

static struct attribute *exynos990_csis_optin_attrs[] = {
	&dev_attr_csis_optin.attr,
	&dev_attr_csis_geom.attr,
	&dev_attr_csis_settle.attr,
	&dev_attr_csis_status.attr,
	NULL,
};

static const struct bin_attribute *const exynos990_csis_optin_bin_attrs[] = {
	&bin_attr_frame_buf,
	NULL,
};

static const struct attribute_group exynos990_csis_optin_group = {
	.attrs = exynos990_csis_optin_attrs,
	.bin_attrs = exynos990_csis_optin_bin_attrs,
};

static const struct attribute_group *exynos990_csis_optin_groups[] = {
	&exynos990_csis_optin_group,
	NULL,
};

static int exynos990_csis_optin_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos990_csis_optin *ctx;
	int csis_irq, dma_irq, ret;

	ctx = devm_kzalloc(dev, sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	ctx->dev = dev;
	ctx->width = DEFAULT_WIDTH;
	ctx->height = DEFAULT_HEIGHT;
	ctx->settle = 7U;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return dev_err_probe(dev, ret, "failed to set 32-bit DMA mask\n");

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

	ctx->dma_top_base = devm_platform_ioremap_resource_byname(pdev, "dma_top");
	if (IS_ERR(ctx->dma_top_base))
		return PTR_ERR(ctx->dma_top_base);

	ctx->sysmmu0_base = devm_platform_ioremap_resource_byname(pdev, "sysmmu0");
	if (IS_ERR(ctx->sysmmu0_base))
		return PTR_ERR(ctx->sysmmu0_base);

	ctx->sysmmu1_base = devm_platform_ioremap_resource_byname(pdev, "sysmmu1");
	if (IS_ERR(ctx->sysmmu1_base))
		return PTR_ERR(ctx->sysmmu1_base);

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

	csis_irq = platform_get_irq(pdev, 0);
	if (csis_irq < 0)
		return csis_irq;
	dma_irq = platform_get_irq(pdev, 1);
	if (dma_irq < 0)
		return dma_irq;

	platform_set_drvdata(pdev, ctx);

	ret = devm_request_irq(dev, csis_irq, csis_optin_csis_isr, 0,
			       "csis4-optin", ctx);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request csis irq\n");

	ret = devm_request_irq(dev, dma_irq, csis_optin_dma_isr, 0,
			       "csis-dma2-optin", ctx);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request dma irq\n");

	pm_runtime_enable(dev);

	dev_info(dev, "CSIS4/DCPHY4 boot-inert opt-in ready (%d clocks, irqs %d/%d)\n",
		 ctx->nr_clks, csis_irq, dma_irq);
	return 0;
}

static void exynos990_csis_optin_remove(struct platform_device *pdev)
{
	struct exynos990_csis_optin *ctx = platform_get_drvdata(pdev);

	csis_optin_teardown(ctx);
	csis_optin_free_buf(ctx);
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
