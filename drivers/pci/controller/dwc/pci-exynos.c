// SPDX-License-Identifier: GPL-2.0
/*
 * PCIe host controller driver for Samsung Exynos SoCs
 *
 * Copyright (C) 2013-2020 Samsung Electronics Co., Ltd.
 *		https://www.samsung.com
 *
 * Author: Jingoo Han <jg1.han@samsung.com>
 *	   Jaehoon Chung <jh80.chung@samsung.com>
 */

#include <linux/capability.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/mfd/syscon.h>
#include <linux/mutex.h>
#include <linux/of_reserved_mem.h>
#include <linux/pci.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/phy/phy.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>

#include "pcie-designware.h"

#define to_exynos_pcie(x)	dev_get_drvdata((x)->dev)

/* PCIe ELBI registers */
#define PCIE_IRQ_PULSE			0x000
#define IRQ_INTA_ASSERT			BIT(0)
#define IRQ_INTB_ASSERT			BIT(2)
#define IRQ_INTC_ASSERT			BIT(4)
#define IRQ_INTD_ASSERT			BIT(6)
#define PCIE_IRQ_LEVEL			0x004
#define PCIE_IRQ_SPECIAL		0x008
#define PCIE_IRQ_EN_PULSE		0x00c
#define PCIE_IRQ_EN_LEVEL		0x010
#define PCIE_IRQ_EN_SPECIAL		0x014
#define PCIE_SW_WAKE			0x018
#define PCIE_BUS_EN			BIT(1)
#define PCIE_CORE_RESET			0x01c
#define PCIE_CORE_RESET_ENABLE		BIT(0)
#define PCIE_STICKY_RESET		0x020
#define PCIE_NONSTICKY_RESET		0x024
#define PCIE_APP_INIT_RESET		0x028
#define PCIE_APP_LTSSM_ENABLE		0x02c
#define PCIE_ELBI_RDLH_LINKUP		0x074
#define PCIE_ELBI_XMLH_LINKUP		BIT(4)
#define PCIE_ELBI_LTSSM_ENABLE		0x1
#define PCIE_ELBI_SLV_AWMISC		0x11c
#define PCIE_ELBI_SLV_ARMISC		0x120
#define PCIE_ELBI_SLV_DBI_ENABLE	BIT(21)

struct exynos_pcie {
	struct dw_pcie			pci;
	void __iomem			*phy_base;
	void __iomem			*pcs_base;
	void __iomem			*cmu_base;
	struct regmap			*sysreg;
	struct regmap			*pmu;
	struct clk_bulk_data		*clks;
	int				num_clks;
	struct phy			*phy;
	struct gpio_desc		*perst;
	struct regulator		*vpcie;
	struct pinctrl			*pinctrl;
	struct pinctrl_state		*pinctrl_active;
	struct mutex			stage_lock;
	unsigned int			stage;
	bool				is_exynos990;
	bool				is_exynos990_hsi2;
	bool				resources_ready;
	bool				vpcie_enabled;
	bool				clks_enabled;
	bool				irq_requested;
	bool				host_attempted;
	bool				host_initialized;
	u32				hsi2_msi_irq_en;
	u32				hsi2_last_irq2;
	u32				hsi2_irq_storm_cnt;
	dma_addr_t			hsi2_msi_target;
	atomic_t			hsi2_irq_hits;
	atomic_t			hsi2_msi_hits;
	bool				hsi2_storm_tripped;
	struct pci_saved_state		*hsi2_rp_state;
	struct regulator_bulk_data	supplies[2];
};

/* Exynos9830/990 HSI1 CMU local gates used by the Gen2 x1 controller. */
#define HSI1_PCIE_MUX_USER		0x0620
#define HSI1_PCIE_REF_GATE		0x2000
#define HSI1_PCIE_DBI_GATE		0x2024
#define HSI1_PCIE_PHY_APB_GATE		0x2028
#define HSI1_PCIE_MSTR_GATE		0x202c
#define HSI1_PCIE_CTRL_APB_GATE		0x2030
#define HSI1_PCIE_PCS_APB_GATE		0x2034
#define HSI1_PCIE_SLV_GATE		0x2038
#define EXYNOS990_CLK_GATE_ENABLE	BIT(21)
#define EXYNOS990_PCIE_PHY_CONTROL	0x0718
#define EXYNOS990_PCIE_SOFT_CORE_RESET	0x01d0
#define EXYNOS990_PCIE_QCH_SEL		0x02c8

/* Exynos9830/990 HSI2 CMU/ELBI/PMU registers used by Gen4 x2 (PCIe2). */
#define HSI2_BUS_MUX_USER		0x0600
#define HSI2_PCIE_MUX_USER		0x0610
#define EXYNOS990_PCIE2_PHY_CONTROL	0x0720
#define HSI2_PCIE_IRQ0			0x000
#define HSI2_IRQ_INTA_ASSERT		BIT(14)
#define HSI2_IRQ_INTB_ASSERT		BIT(16)
#define HSI2_IRQ_INTC_ASSERT		BIT(18)
#define HSI2_IRQ_INTD_ASSERT		BIT(20)
#define HSI2_PCIE_IRQ1			0x004
#define HSI2_PCIE_IRQ2			0x008
#define HSI2_PCIE_IRQ0_EN		0x010
#define HSI2_PCIE_IRQ1_EN		0x014
#define HSI2_PCIE_IRQ2_EN		0x018
#define HSI2_PCIE_APP_LTSSM_ENABLE	0x054
#define HSI2_PCIE_ELBI_RDLH_LINKUP	0x02c8
#define HSI2_PCIE_LINKDOWN_RST_CTRL_SEL	0x03a0
#define HSI2_PCIE_LINKDOWN_RST_MANUAL	BIT(1)
#define HSI2_PCIE_SOFT_RESET		0x03a4
#define HSI2_SOFT_PWR_RESET		BIT(1)
#define HSI2_PCIE_QCH_SEL		0x03a8
#define HSI2_PCS_PORT_RESET		0x1400
#define HSI2_PCS_PHY_INIT_RESET		0x1404
#define HSI2_PHY_CMN_RESET		0x1408
#define EXYNOS990_HSI2_DBI2_OFFSET	0x100000

struct exynos990_phy_reg {
	u16 reg;
	u8 val;
};

static void exynos990_cmu_gate(struct exynos_pcie *ep, u32 reg)
{
	u32 val = readl(ep->cmu_base + reg);

	writel(val | EXYNOS990_CLK_GATE_ENABLE, ep->cmu_base + reg);
}

static void exynos990_pcie_enable_clocks(struct exynos_pcie *ep)
{
	static const u32 hsi1_gates[] = {
		HSI1_PCIE_REF_GATE, HSI1_PCIE_DBI_GATE, HSI1_PCIE_PHY_APB_GATE,
		HSI1_PCIE_MSTR_GATE, HSI1_PCIE_CTRL_APB_GATE,
		HSI1_PCIE_PCS_APB_GATE, HSI1_PCIE_SLV_GATE,
	};
	u32 val;
	size_t i;

	/* Select the CLKCMU_HSI1_PCIE parent and ungate every Gen2 path. */
	val = readl(ep->cmu_base + HSI1_PCIE_MUX_USER);
	writel(val | BIT(4), ep->cmu_base + HSI1_PCIE_MUX_USER);
	for (i = 0; i < ARRAY_SIZE(hsi1_gates); i++)
		exynos990_cmu_gate(ep, hsi1_gates[i]);
}

static void exynos990_hsi2_enable_clocks(struct exynos_pcie *ep)
{
	static const u32 hsi2_gates[] = {
		0x2018, /* PCIE_GEN4_1_DBI_ACLK_UG */
		0x201c, /* PCIE_GEN4_1_MSTR_ACLK_UG */
		0x2020, /* PCIE_GEN4_1_SLV_ACLK_UG */
		0x2024, /* PCIE_GEN4_1_I_DRIVER_APB_CLK */
		0x2028, /* PCIE_GEN4_1_PHY_REFCLK_IN */
		0x202c, /* PCIE_GEN4_1_PCS_APB_PCLK */
		0x2030, /* PCIE_GEN4_1_PMA_APB_PCLK */
		0x2034, /* PCIE_IA_GEN4_1_I_CLK */
		0x2048, /* SYSREG_HSI2_PCLK */
	};
	u32 val;
	size_t i;

	val = readl(ep->cmu_base + HSI2_BUS_MUX_USER);
	writel(val | BIT(4), ep->cmu_base + HSI2_BUS_MUX_USER);
	val = readl(ep->cmu_base + HSI2_PCIE_MUX_USER);
	writel(val | BIT(4), ep->cmu_base + HSI2_PCIE_MUX_USER);
	for (i = 0; i < ARRAY_SIZE(hsi2_gates); i++)
		exynos990_cmu_gate(ep, hsi2_gates[i]);
}

static void exynos990_hsi2_pulse_reset(struct exynos_pcie *ep, u32 reg)
{
	struct dw_pcie *pci = &ep->pci;

	writel(0x1, pci->elbi_base + reg);
	udelay(10);
	writel(0x0, pci->elbi_base + reg);
	mdelay(1);
}

static int exynos990_hsi2_phy_init(struct exynos_pcie *ep)
{
	static const struct exynos990_phy_reg evt1_cmn[] = {
		{ 0x0018, 0x50 }, { 0x0048, 0x33 }, { 0x0068, 0x01 },
		{ 0x0070, 0x12 }, { 0x0078, 0x7f }, { 0x0084, 0x0a },
		{ 0x0088, 0x58 }, { 0x008c, 0x00 }, { 0x0090, 0x21 },
		{ 0x0104, 0xb6 }, { 0x0458, 0x06 }, { 0x0550, 0x38 },
		{ 0x05b0, 0x34 },
	};
	/* Per-lane EVT1 Gen4 PHY table (lane 0 base +0x000, lane 1 +0x800). */
	static const struct exynos990_phy_reg evt1_lane[] = {
		{ 0x08d0, 0x01 }, { 0x08f4, 0x30 }, { 0x090c, 0x60 },
		{ 0x09b4, 0x06 }, { 0x09c0, 0x3f }, { 0x09c4, 0xfb },
		{ 0x0a6c, 0x03 }, { 0x0b40, 0x06 }, { 0x0b44, 0x06 },
		{ 0x0b48, 0x06 }, { 0x0b4c, 0x06 }, { 0x0b50, 0x00 },
		{ 0x0b54, 0x00 }, { 0x0b58, 0x00 }, { 0x0b5c, 0x03 },
		{ 0x0c44, 0x16 }, { 0x0c48, 0x16 }, { 0x0c4c, 0x16 },
		{ 0x0c50, 0x16 }, { 0x0c54, 0x0a }, { 0x0c58, 0x0a },
		{ 0x0c5c, 0x0a }, { 0x0c60, 0x0a }, { 0x0c64, 0x08 },
		{ 0x0c68, 0x08 }, { 0x0c6c, 0x02 }, { 0x0c70, 0x0a },
		{ 0x0ca8, 0xe7 }, { 0x0cac, 0x00 }, { 0x0cb0, 0x0e },
		{ 0x0ccc, 0x1c }, { 0x0cd4, 0x05 }, { 0x0cd8, 0x77 },
		{ 0x0cdc, 0x7a }, { 0x0db4, 0x2f },
		/* Gen4 0709 tuning overrides */
		{ 0x0c70, 0x00 }, { 0x0ca8, 0xe7 }, { 0x0cac, 0x00 },
		{ 0x0cb0, 0x0a }, { 0x09b4, 0xc0 }, { 0x0a6c, 0x01 },
		{ 0x0ba8, 0x01 }, { 0x0c08, 0x04 }, { 0x0c40, 0x06 },
		{ 0x0b4c, 0x04 },
		{ 0x0908, 0x05 }, { 0x0840, 0x10 }, { 0x082c, 0x08 },
	};
	struct dw_pcie *pci = &ep->pci;
	u32 pmu_before, pmu_after;
	size_t i;
	int lane, ret;

	ret = regmap_read(ep->pmu, EXYNOS990_PCIE2_PHY_CONTROL, &pmu_before);
	if (ret)
		return ret;
	ret = regmap_update_bits(ep->pmu, EXYNOS990_PCIE2_PHY_CONTROL,
				 BIT(0), BIT(0));
	if (ret)
		return ret;
	ret = regmap_read(ep->pmu, EXYNOS990_PCIE2_PHY_CONTROL, &pmu_after);
	if (ret)
		return ret;
	dev_info(pci->dev, "Exynos990 PCIe2 PMU+0x720: %08x->%08x\n",
		 pmu_before, pmu_after);

	/* Clear PHY power-down and force PCS pclk before PHY calibration. */
	writel(0x0, ep->phy_base + 0x400);
	writel(0x0d, ep->pcs_base + 0x0180);

	exynos990_hsi2_pulse_reset(ep, HSI2_PCS_PHY_INIT_RESET);
	exynos990_hsi2_pulse_reset(ep, HSI2_PCS_PORT_RESET);
	exynos990_hsi2_pulse_reset(ep, HSI2_PHY_CMN_RESET);

	writel(0x28, ep->phy_base + 0x00d8);
	for (i = 0; i < ARRAY_SIZE(evt1_cmn); i++)
		writel(evt1_cmn[i].val, ep->phy_base + evt1_cmn[i].reg);
	for (lane = 0; lane < 2; lane++) {
		u32 off = lane * 0x800;

		for (i = 0; i < ARRAY_SIZE(evt1_lane); i++)
			writel(evt1_lane[i].val,
			       ep->phy_base + evt1_lane[i].reg + off);
	}
	writel(0x20, ep->phy_base + 0x0450);

	/* Disable AES and DFE, release PCS port reset, and configure PCS. */
	writel(0x0, ep->phy_base + 0x0550);
	writel(0x1, ep->phy_base + 0x0b9c);
	writel(0x1, ep->phy_base + 0x139c);
	writel(0x1, pci->elbi_base + HSI2_PCS_PORT_RESET);
	mdelay(1);

	writel(0x700d5, ep->pcs_base + 0x0154);
	writel(0x700d5, ep->pcs_base + 0x0954);
	writel(0x300ff, ep->pcs_base + 0x0150);

	return 0;
}

static int exynos990_pcie_phy_init(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	static const u32 cmn[] = {
		0x01, 0xe1, 0x05, 0x00, 0x88, 0x88, 0x88, 0x0c,
		0x71, 0x45, 0x65, 0x24, 0x33, 0x18, 0xe3, 0xfc,
		0xd8, 0x05, 0xe6, 0x80, 0x00, 0x00, 0x00, 0x00,
		0x60, 0x11, 0x00, 0xa0, 0x05, 0x04, 0x18, 0x88,
		0xc0, 0xff, 0x9b, 0x52, 0x22, 0x30, 0x4f, 0xdc,
		0x40, 0x00, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x80,
	};
	static const u32 trsv[] = {
		0x31, 0x40, 0x37, 0x99, 0x85, 0x00, 0xc0, 0xff,
		0xff, 0x3f, 0x8c, 0xc8, 0x02, 0x01, 0x88, 0x80,
		0x06, 0x90, 0x6c, 0x66, 0x09, 0x61, 0x42, 0x44,
		0xc6, 0x50, 0x0a, 0x33, 0x58, 0xe7, 0x20, 0x22,
		0x80, 0x38, 0x05, 0x85, 0x00, 0x00, 0x00, 0x7e,
		0x00, 0x00, 0x55, 0x15, 0xac, 0xaa, 0x3e, 0x00,
		0x00, 0x00, 0x20, 0x3f, 0x00, 0x03, 0x40, 0x00,
		0x10, 0x07, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
		0x05, 0x85, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00,
	};
	u32 pmu_before, pmu_after;
	u32 sr0_before, sr0_after;
	u32 src_before, src_after;
	u32 val;
	int ret;
	int i;

	/* PHY power and lane-0 routing, from Samsung's Exynos9830 BSP (z3s ref). */
	ret = regmap_read(ep->pmu, EXYNOS990_PCIE_PHY_CONTROL, &pmu_before);
	if (ret)
		return ret;
	ret = regmap_update_bits(ep->pmu, EXYNOS990_PCIE_PHY_CONTROL,
				 BIT(0), BIT(0));
	if (ret)
		return ret;
	ret = regmap_read(ep->pmu, EXYNOS990_PCIE_PHY_CONTROL, &pmu_after);
	if (ret)
		return ret;

	ret = regmap_read(ep->sysreg, 0, &sr0_before);
	if (ret)
		return ret;
	ret = regmap_write(ep->sysreg, 0, sr0_before | BIT(1));
	if (ret)
		return ret;
	ret = regmap_read(ep->sysreg, 0, &sr0_after);
	if (ret)
		return ret;

	ret = regmap_read(ep->sysreg, 0xc, &src_before);
	if (ret)
		return ret;
	val = src_before;
	val &= ~GENMASK(7, 2);
	val |= 0x3 << 2;
	val &= ~BIT(1);
	val |= BIT(12);
	ret = regmap_write(ep->sysreg, 0xc, val);
	if (ret)
		return ret;
	ret = regmap_read(ep->sysreg, 0xc, &src_after);
	if (ret)
		return ret;

	dev_info(pci->dev,
		 "Exynos990 PCIe0 PHY syscon: pmu+0x718 %08x->%08x sysreg+0x0 %08x->%08x sysreg+0xc %08x->%08x\n",
		 pmu_before, pmu_after, sr0_before, sr0_after,
		 src_before, src_after);

	/* BCM4375 PCS global reset. */
	writel(1, pci->elbi_base + 0x288);
	udelay(10);
	writel(0, pci->elbi_base + 0x288);
	udelay(10);
	writel(1, pci->elbi_base + 0x288);
	udelay(10);

	for (i = 0; i < ARRAY_SIZE(cmn); i++)
		writel(cmn[i], ep->phy_base + i * 4);
	for (i = 0; i < ARRAY_SIZE(trsv); i++)
		writel(trsv[i], ep->phy_base + (0x30 + i) * 4);

	writel(0x70, ep->pcs_base + 0xf8);
	writel(0x87, ep->pcs_base + 0x100);
	writel(0x50, ep->pcs_base + 0x104);
	val = readl(ep->pcs_base + 0x0c);
	writel((val & ~BIT(1)) | BIT(4), ep->pcs_base + 0x0c);

	/* MAC, common PHY and CDR reset sequence for Broadcom Wi-Fi. */
	writel(1, pci->elbi_base + 0x290);
	udelay(10);
	writel(0, pci->elbi_base + 0x290);
	udelay(10);
	writel(1, pci->elbi_base + 0x290);
	udelay(10);
	writel(1, pci->elbi_base + 0x28c);
	udelay(10);
	writel(0, pci->elbi_base + 0x28c);
	udelay(10);
	writel(1, pci->elbi_base + 0x28c);
	udelay(100);
	val = readl(ep->pcs_base + 0xd0);
	writel(val | (0x3 << 6), ep->pcs_base + 0xd0);
	udelay(20);
	val = readl(ep->pcs_base + 0xd0) & ~(0x3 << 6);
	writel(val | (0x2 << 6), ep->pcs_base + 0xd0);
	writel(val, ep->pcs_base + 0xd0);

	return 0;
}

static void exynos_pcie_writel(void __iomem *base, u32 val, u32 reg)
{
	writel(val, base + reg);
}

static u32 exynos_pcie_readl(void __iomem *base, u32 reg)
{
	return readl(base + reg);
}

static void exynos_pcie_sideband_dbi_w_mode(struct exynos_pcie *ep, bool on)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	val = exynos_pcie_readl(pci->elbi_base, PCIE_ELBI_SLV_AWMISC);
	if (on)
		val |= PCIE_ELBI_SLV_DBI_ENABLE;
	else
		val &= ~PCIE_ELBI_SLV_DBI_ENABLE;
	exynos_pcie_writel(pci->elbi_base, val, PCIE_ELBI_SLV_AWMISC);
}

static void exynos_pcie_sideband_dbi_r_mode(struct exynos_pcie *ep, bool on)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	val = exynos_pcie_readl(pci->elbi_base, PCIE_ELBI_SLV_ARMISC);
	if (on)
		val |= PCIE_ELBI_SLV_DBI_ENABLE;
	else
		val &= ~PCIE_ELBI_SLV_DBI_ENABLE;
	exynos_pcie_writel(pci->elbi_base, val, PCIE_ELBI_SLV_ARMISC);
}

static void exynos_pcie_assert_core_reset(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	val = exynos_pcie_readl(pci->elbi_base, PCIE_CORE_RESET);
	val &= ~PCIE_CORE_RESET_ENABLE;
	exynos_pcie_writel(pci->elbi_base, val, PCIE_CORE_RESET);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_STICKY_RESET);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_NONSTICKY_RESET);
}

static void exynos_pcie_deassert_core_reset(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	val = exynos_pcie_readl(pci->elbi_base, PCIE_CORE_RESET);
	val |= PCIE_CORE_RESET_ENABLE;

	exynos_pcie_writel(pci->elbi_base, val, PCIE_CORE_RESET);
	exynos_pcie_writel(pci->elbi_base, 1, PCIE_STICKY_RESET);
	exynos_pcie_writel(pci->elbi_base, 1, PCIE_NONSTICKY_RESET);
	exynos_pcie_writel(pci->elbi_base, 1, PCIE_APP_INIT_RESET);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_APP_INIT_RESET);
}

static int exynos_pcie_start_link(struct dw_pcie *pci)
{
	struct exynos_pcie *ep = to_exynos_pcie(pci);
	u32 val;

	if (ep->is_exynos990) {
		/* Keep PERST asserted during PHY setup, then release cleanly. */
		gpiod_set_value_cansleep(ep->perst, 0);
		usleep_range(18000, 20000);
	}

	if (ep->is_exynos990_hsi2) {
		exynos_pcie_writel(pci->elbi_base, HSI2_PCIE_LINKDOWN_RST_MANUAL,
				   HSI2_PCIE_LINKDOWN_RST_CTRL_SEL);
		exynos_pcie_writel(pci->elbi_base, PCIE_ELBI_LTSSM_ENABLE,
				   HSI2_PCIE_APP_LTSSM_ENABLE);
		dev_info(pci->dev,
			 "Exynos990 PCIe2 start_link: LTSSM enabled (elbi_linkup=0x%08x)\n",
			 exynos_pcie_readl(pci->elbi_base,
					   HSI2_PCIE_ELBI_RDLH_LINKUP));
		return 0;
	}

	val = exynos_pcie_readl(pci->elbi_base, PCIE_SW_WAKE);
	val &= ~PCIE_BUS_EN;
	exynos_pcie_writel(pci->elbi_base, val, PCIE_SW_WAKE);

	/* assert LTSSM enable */
	exynos_pcie_writel(pci->elbi_base, PCIE_ELBI_LTSSM_ENABLE,
			  PCIE_APP_LTSSM_ENABLE);
	return 0;
}

static void exynos_pcie_stop_link(struct dw_pcie *pci)
{
	struct exynos_pcie *ep = to_exynos_pcie(pci);

	if (!ep->is_exynos990)
		return;

	if (ep->is_exynos990_hsi2) {
		dev_info(pci->dev,
			 "Exynos990 PCIe2 stop_link: disabling LTSSM (elbi_linkup=0x%08x)\n",
			 exynos_pcie_readl(pci->elbi_base,
					   HSI2_PCIE_ELBI_RDLH_LINKUP));
		exynos_pcie_writel(pci->elbi_base, 0,
				   HSI2_PCIE_APP_LTSSM_ENABLE);
		if (ep->perst)
			gpiod_set_value_cansleep(ep->perst, 1);
		return;
	}

	exynos_pcie_writel(pci->elbi_base, 0, PCIE_APP_LTSSM_ENABLE);
}

static void exynos_pcie_clear_irq_pulse(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	if (ep->is_exynos990_hsi2) {
		static const u32 regs[] = {
			HSI2_PCIE_IRQ0, HSI2_PCIE_IRQ1, HSI2_PCIE_IRQ2,
		};
		size_t i;

		for (i = 0; i < ARRAY_SIZE(regs); i++) {
			val = exynos_pcie_readl(pci->elbi_base, regs[i]);
			if (val)
				exynos_pcie_writel(pci->elbi_base, val, regs[i]);
		}
		return;
	}

	val = exynos_pcie_readl(pci->elbi_base, PCIE_IRQ_PULSE);
	if (val)
		exynos_pcie_writel(pci->elbi_base, val, PCIE_IRQ_PULSE);
}

static irqreturn_t exynos_pcie_irq_handler(int irq, void *arg)
{
	struct exynos_pcie *ep = arg;
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	if (ep->is_exynos990 && ep->stage < (ep->is_exynos990_hsi2 ? 3 : 2))
		return IRQ_NONE;

	if (ep->is_exynos990_hsi2) {
		u32 irq0, irq1, irq2, irq2_en;
		bool handled = false;

		irq0 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ0);
		irq1 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ1);
		irq2 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ2);
		irq2_en = READ_ONCE(ep->hsi2_msi_irq_en);

		if (irq2_en && (irq2 & irq2_en)) {
			u32 intr_sts = 0;
			int hits = atomic_inc_return(&ep->hsi2_irq_hits);

			WRITE_ONCE(ep->hsi2_last_irq2, irq2);
			if (pci->pp.irq_domain)
				intr_sts = dw_pcie_readl_dbi(pci, PCIE_MSI_INTR0_STATUS);

			if (intr_sts) {
				int mhits = atomic_inc_return(&ep->hsi2_msi_hits);

				ep->hsi2_irq_storm_cnt = 0;
				if (mhits <= 8)
					dev_info(pci->dev,
						 "PCIe2 MSI IRQ: hit=%d irq2=0x%08x intr_sts=0x%08x\n",
						 mhits, irq2, intr_sts);
				dw_handle_msi_irq(&pci->pp);
				handled = true;
			} else {
				if (hits <= 8)
					dev_info(pci->dev,
						 "PCIe2 IRQ2 (no MSI): hit=%d irq2=0x%08x en=0x%08x\n",
						 hits, irq2, irq2_en);
				if (++ep->hsi2_irq_storm_cnt >= 16) {
					exynos_pcie_writel(pci->elbi_base, 0,
							   HSI2_PCIE_IRQ2_EN);
					WRITE_ONCE(ep->hsi2_msi_irq_en, 0);
					WRITE_ONCE(ep->hsi2_storm_tripped, true);
					dev_warn(pci->dev,
						 "PCIe2 IRQ2 storm guard tripped (irq2=0x%08x en=0x%08x); masked IRQ2_EN\n",
						 irq2, irq2_en);
				}
			}
		}

		if (irq0) {
			exynos_pcie_writel(pci->elbi_base, irq0, HSI2_PCIE_IRQ0);
			handled = true;
		}
		if (irq1) {
			exynos_pcie_writel(pci->elbi_base, irq1, HSI2_PCIE_IRQ1);
			handled = true;
		}
		if (irq2) {
			exynos_pcie_writel(pci->elbi_base, irq2, HSI2_PCIE_IRQ2);
			handled = true;
		}
		return handled ? IRQ_HANDLED : IRQ_NONE;
	}

	val = exynos_pcie_readl(pci->elbi_base, PCIE_IRQ_PULSE);
	if (!val)
		return IRQ_NONE;

	exynos_pcie_writel(pci->elbi_base, val, PCIE_IRQ_PULSE);
	return IRQ_HANDLED;
}

static void exynos_pcie_enable_irq_pulse(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	u32 val;

	if (ep->is_exynos990_hsi2) {
		val = HSI2_IRQ_INTA_ASSERT | HSI2_IRQ_INTB_ASSERT |
		      HSI2_IRQ_INTC_ASSERT | HSI2_IRQ_INTD_ASSERT;
		exynos_pcie_writel(pci->elbi_base, val, HSI2_PCIE_IRQ0_EN);
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ1_EN);
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ2_EN);
		return;
	}

	val = IRQ_INTA_ASSERT | IRQ_INTB_ASSERT |
	      IRQ_INTC_ASSERT | IRQ_INTD_ASSERT;
	exynos_pcie_writel(pci->elbi_base, val, PCIE_IRQ_EN_PULSE);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_IRQ_EN_LEVEL);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_IRQ_EN_SPECIAL);
}

static void exynos_pcie_disable_irq_pulse(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;

	if (ep->is_exynos990_hsi2) {
		WRITE_ONCE(ep->hsi2_msi_irq_en, 0);
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ0_EN);
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ1_EN);
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ2_EN);
		exynos_pcie_clear_irq_pulse(ep);
		return;
	}

	exynos_pcie_writel(pci->elbi_base, 0, PCIE_IRQ_EN_PULSE);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_IRQ_EN_LEVEL);
	exynos_pcie_writel(pci->elbi_base, 0, PCIE_IRQ_EN_SPECIAL);
	exynos_pcie_clear_irq_pulse(ep);
}

static u32 exynos_pcie_read_dbi(struct dw_pcie *pci, void __iomem *base,
				u32 reg, size_t size)
{
	struct exynos_pcie *ep = to_exynos_pcie(pci);
	u32 val;

	if (ep->is_exynos990_hsi2) {
		dw_pcie_read(base + reg, size, &val);
		return val;
	}

	exynos_pcie_sideband_dbi_r_mode(ep, true);
	dw_pcie_read(base + reg, size, &val);
	exynos_pcie_sideband_dbi_r_mode(ep, false);
	return val;
}

static void exynos_pcie_write_dbi(struct dw_pcie *pci, void __iomem *base,
				  u32 reg, size_t size, u32 val)
{
	struct exynos_pcie *ep = to_exynos_pcie(pci);

	if (ep->is_exynos990_hsi2) {
		dw_pcie_write(base + reg, size, val);
		return;
	}

	exynos_pcie_sideband_dbi_w_mode(ep, true);
	dw_pcie_write(base + reg, size, val);
	exynos_pcie_sideband_dbi_w_mode(ep, false);
}

static int exynos_pcie_rd_own_conf(struct pci_bus *bus, unsigned int devfn,
				   int where, int size, u32 *val)
{
	struct dw_pcie *pci = to_dw_pcie_from_pp(bus->sysdata);

	if (PCI_SLOT(devfn))
		return PCIBIOS_DEVICE_NOT_FOUND;

	*val = dw_pcie_read_dbi(pci, where, size);
	return PCIBIOS_SUCCESSFUL;
}

static int exynos_pcie_wr_own_conf(struct pci_bus *bus, unsigned int devfn,
				   int where, int size, u32 val)
{
	struct dw_pcie *pci = to_dw_pcie_from_pp(bus->sysdata);

	if (PCI_SLOT(devfn))
		return PCIBIOS_DEVICE_NOT_FOUND;

	dw_pcie_write_dbi(pci, where, size, val);
	return PCIBIOS_SUCCESSFUL;
}

static struct pci_ops exynos_pci_ops = {
	.read = exynos_pcie_rd_own_conf,
	.write = exynos_pcie_wr_own_conf,
};

static u32 exynos990_pcie_read_linkup(struct exynos_pcie *ep)
{
	u32 reg = ep->is_exynos990_hsi2 ? HSI2_PCIE_ELBI_RDLH_LINKUP
					: PCIE_ELBI_RDLH_LINKUP;

	return exynos_pcie_readl(ep->pci.elbi_base, reg);
}

static bool exynos_pcie_link_up(struct dw_pcie *pci)
{
	struct exynos_pcie *ep = to_exynos_pcie(pci);
	u32 val = exynos990_pcie_read_linkup(ep);

	if (ep->is_exynos990_hsi2) {
		val &= 0x3f;
		return val >= 0x11 && val <= 0x14;
	}

	if (ep->is_exynos990) {
		val &= 0x1f;
		return val >= 0x0d && val <= 0x14;
	}

	return val & PCIE_ELBI_XMLH_LINKUP;
}

/*
 * Linux 7.1 dw_pcie_iatu_detect() falls back to IATU_UNROLL and dereferences
 * unmapped dbi_base + 0x300000 if PCIE_ATU_VIEWPORT reads 0xffffffff.
 * Confirm DBI responsiveness before entering DWC core setup.
 */
static int exynos990_pcie_check_dbi(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	const char *tag = ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0";
	u32 id, iatu_vp;

	id = dw_pcie_readl_dbi(pci, PCI_VENDOR_ID);
	iatu_vp = dw_pcie_readl_dbi(pci, PCIE_ATU_VIEWPORT);
	dev_info(pci->dev,
		 "Exynos990 %s DBI check: id=0x%08x iatu_vp=0x%08x\n",
		 tag, id, iatu_vp);

	if (id == 0xffffffff || id == 0 ||
	    (!ep->is_exynos990_hsi2 && iatu_vp == 0xffffffff)) {
		dev_err(pci->dev,
			"Exynos990 %s DBI unresponsive (id=0x%08x iatu_vp=0x%08x); aborting before iATU detect\n",
			tag, id, iatu_vp);
		return -EIO;
	}

	return 0;
}

static void exynos990_pcie_disable_aspm(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	const char *tag = ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0";
	u8 offset;
	u32 before, after;

	offset = dw_pcie_find_capability(pci, PCI_CAP_ID_EXP);
	if (!offset) {
		dev_warn(pci->dev, "Exynos990 %s: PCI_CAP_ID_EXP not found\n",
			 tag);
		return;
	}

	/*
	 * Linux 6.18+ overrides ASPM L0s/L1 on DT platforms during scan, whereas
	 * z3s (6.12) ran with ASPM inactive. Mask L0s/L1 on the Root Port so
	 * scan does not enable L1 before Exynos990 L1/QCH support is proven.
	 */
	dw_pcie_dbi_ro_wr_en(pci);
	before = dw_pcie_readl_dbi(pci, offset + PCI_EXP_LNKCAP);
	dw_pcie_writel_dbi(pci, offset + PCI_EXP_LNKCAP,
			   before & ~(PCI_EXP_LNKCAP_ASPM_L0S |
				      PCI_EXP_LNKCAP_ASPM_L1));
	after = dw_pcie_readl_dbi(pci, offset + PCI_EXP_LNKCAP);
	dw_pcie_dbi_ro_wr_dis(pci);

	dev_info(pci->dev,
		 "Exynos990 %s Root Port LNKCAP ASPM mask: 0x%08x -> 0x%08x\n",
		 tag, before, after);
}

static void exynos990_hsi2_rc_init(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	struct dw_pcie_rp *pp = &pci->pp;

	exynos990_pcie_disable_aspm(ep);

	/*
	 * Mask Root Port BAR0/BAR1/ROM BAR in DBI2 (+0x100000)
	 * so EP BAR0 sits at CPU 0x14000000 (PCI 0x14d00000),
	 * matching stock /cpif/pci_db_addr = 0x14d60000.
	 */
	pci->dbi_base2 = pci->dbi_base + EXYNOS990_HSI2_DBI2_OFFSET;
	dw_pcie_dbi_ro_wr_en(pci);
	dw_pcie_writel_dbi2(pci, PCI_BASE_ADDRESS_0, 0);
	dw_pcie_writel_dbi2(pci, PCI_BASE_ADDRESS_1, 0);
	dw_pcie_writel_dbi2(pci, PCI_ROM_ADDRESS1, 0);
	dw_pcie_dbi_ro_wr_dis(pci);
	if (ep->hsi2_msi_target)
		pp->msi_data = ep->hsi2_msi_target;
	dev_info(pci->dev,
		 "Exynos990 PCIe2 cleared RP DBI2 BAR0/BAR1/ROM1 masks\n");
	exynos_pcie_enable_irq_pulse(ep);
}

static int exynos_pcie_host_init(struct dw_pcie_rp *pp)
{
	struct dw_pcie *pci = to_dw_pcie_from_pp(pp);
	struct exynos_pcie *ep = to_exynos_pcie(pci);
	int ret;

	pp->bridge->ops = &exynos_pci_ops;

	if (ep->is_exynos990) {
		if (ep->stage < 3)
			return -EINVAL;

		gpiod_set_value_cansleep(ep->perst, 1);
		ret = exynos990_pcie_check_dbi(ep);
		if (ret)
			return ret;

		if (ep->is_exynos990_hsi2) {
			exynos990_hsi2_rc_init(ep);
			return 0;
		}
		exynos990_pcie_disable_aspm(ep);
		exynos_pcie_enable_irq_pulse(ep);
		return 0;
	}

	exynos_pcie_assert_core_reset(ep);

	phy_init(ep->phy);
	phy_power_on(ep->phy);

	exynos_pcie_deassert_core_reset(ep);
	exynos_pcie_enable_irq_pulse(ep);

	return 0;
}

static void exynos_pcie_host_deinit(struct dw_pcie_rp *pp)
{
	struct dw_pcie *pci = to_dw_pcie_from_pp(pp);
	struct exynos_pcie *ep = to_exynos_pcie(pci);

	if (!ep->is_exynos990)
		return;

	exynos_pcie_disable_irq_pulse(ep);
	if (ep->perst)
		gpiod_set_value_cansleep(ep->perst, 1);
}

static const struct dw_pcie_host_ops exynos_pcie_host_ops = {
	.init = exynos_pcie_host_init,
	.deinit = exynos_pcie_host_deinit,
};

static int exynos_add_pcie_port(struct exynos_pcie *ep,
				struct platform_device *pdev)
{
	struct dw_pcie *pci = &ep->pci;
	struct dw_pcie_rp *pp = &pci->pp;
	struct device *dev = &pdev->dev;
	int ret;

	pp->irq = platform_get_irq(pdev, 0);
	if (pp->irq < 0)
		return pp->irq;

	if (ep->is_exynos990) {
		/* Clocks and PHY are already active (stage >= 3); mask/clear before IRQ registration. */
		exynos_pcie_disable_irq_pulse(ep);
		ret = request_irq(pp->irq, exynos_pcie_irq_handler,
				  IRQF_SHARED, "exynos-pcie", ep);
		if (ret) {
			dev_err(dev, "failed to request irq %d: %d\n", pp->irq, ret);
			return ret;
		}
		ep->irq_requested = true;

		pp->ops = &exynos_pcie_host_ops;
		pp->msi_irq[0] = -ENODEV;
		pp->defer_probe = true;
		pp->defer_ep_bind = true;

		ret = dw_pcie_host_init(pp);
		if (ret) {
			dev_err(dev, "failed to initialize host: %d\n", ret);
			exynos_pcie_disable_irq_pulse(ep);
			if (ep->perst)
				gpiod_set_value_cansleep(ep->perst, 1);
			free_irq(pp->irq, ep);
			ep->irq_requested = false;
			return ret;
		}
		return 0;
	}

	ret = devm_request_irq(dev, pp->irq, exynos_pcie_irq_handler,
			       IRQF_SHARED, "exynos-pcie", ep);
	if (ret) {
		dev_err(dev, "failed to request irq\n");
		return ret;
	}

	pp->ops = &exynos_pcie_host_ops;
	pp->msi_irq[0] = -ENODEV;

	ret = dw_pcie_host_init(pp);
	if (ret) {
		dev_err(dev, "failed to initialize host\n");
		return ret;
	}

	return 0;
}

static int exynos990_pcie_acquire_resources(struct platform_device *pdev,
					    struct exynos_pcie *ep)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct resource *res;

	if (ep->resources_ready)
		return 0;

	ep->pci.elbi_base = devm_platform_ioremap_resource_byname(pdev, "elbi");
	if (IS_ERR(ep->pci.elbi_base))
		return PTR_ERR(ep->pci.elbi_base);
	ep->phy_base = devm_platform_ioremap_resource_byname(pdev, "phy");
	if (IS_ERR(ep->phy_base))
		return PTR_ERR(ep->phy_base);
	ep->pcs_base = devm_platform_ioremap_resource_byname(pdev, "pcs");
	if (IS_ERR(ep->pcs_base))
		return PTR_ERR(ep->pcs_base);
	ep->cmu_base = devm_platform_ioremap_resource_byname(pdev, "cmu");
	if (IS_ERR(ep->cmu_base))
		return PTR_ERR(ep->cmu_base);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dbi");
	if (!res)
		return -ENODEV;
	ep->pci.dbi_base = devm_pci_remap_cfg_resource(dev, res);
	if (IS_ERR(ep->pci.dbi_base))
		return PTR_ERR(ep->pci.dbi_base);
	ep->pci.dbi_phys_addr = res->start;

	ep->sysreg = syscon_regmap_lookup_by_phandle(np, "samsung,sysreg");
	if (IS_ERR(ep->sysreg))
		return PTR_ERR(ep->sysreg);
	ep->pmu = syscon_regmap_lookup_by_phandle(np, "samsung,pmu");
	if (IS_ERR(ep->pmu))
		return PTR_ERR(ep->pmu);

	ep->num_clks = devm_clk_bulk_get_all(dev, &ep->clks);
	if (ep->num_clks < 0)
		return ep->num_clks;

	ep->vpcie = devm_regulator_get_optional(dev, "vpcie");
	if (IS_ERR(ep->vpcie)) {
		/*
		 * PCIe2 (HSI2) is externally powered by the modem PMIC; only
		 * accept absent vpcie in the stage > 0 opt-in path.
		 */
		if (ep->is_exynos990_hsi2 && PTR_ERR(ep->vpcie) == -ENODEV) {
			ep->vpcie = NULL;
			dev_info(dev, "Exynos990 PCIe2 (HSI2): no vpcie supply (external power)\n");
		} else {
			return dev_err_probe(dev, PTR_ERR(ep->vpcie),
					     "failed to get vpcie supply\n");
		}
	}

	ep->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ep->pinctrl))
		return dev_err_probe(dev, PTR_ERR(ep->pinctrl),
				     "failed to get pinctrl\n");
	ep->pinctrl_active = pinctrl_lookup_state(ep->pinctrl, "active");
	if (IS_ERR(ep->pinctrl_active))
		return dev_err_probe(dev, PTR_ERR(ep->pinctrl_active),
				     "failed to lookup active pinctrl state\n");

	ep->perst = devm_gpiod_get_optional(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ep->perst))
		return dev_err_probe(dev, PTR_ERR(ep->perst),
				     "failed to get PERST GPIO\n");

	ep->resources_ready = true;
	return 0;
}

static void exynos990_pcie_log_stage(struct exynos_pcie *ep, unsigned int stage,
				     const char *msg)
{
	struct dw_pcie *pci = &ep->pci;
	u32 linkup = exynos990_pcie_read_linkup(ep);
	u32 irq0 = exynos_pcie_readl(pci->elbi_base,
				     ep->is_exynos990_hsi2 ? HSI2_PCIE_IRQ0
							   : PCIE_IRQ_PULSE);
	u32 irq1 = exynos_pcie_readl(pci->elbi_base,
				     ep->is_exynos990_hsi2 ? HSI2_PCIE_IRQ1
							   : PCIE_IRQ_LEVEL);
	u32 irq2 = exynos_pcie_readl(pci->elbi_base,
				     ep->is_exynos990_hsi2 ? HSI2_PCIE_IRQ2
							   : PCIE_IRQ_SPECIAL);

	dev_info(pci->dev,
		 "Exynos990 %s stage %u: %s (linkup=0x%08x irq=0x%08x/%08x/%08x)\n",
		 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0",
		 stage, msg, linkup, irq0, irq1, irq2);
}

static struct pci_dev *exynos990_hsi2_get_root_port(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;

	if (!ep->is_exynos990_hsi2 || !pci->pp.bridge || !pci->pp.bridge->bus)
		return NULL;

	return pci_get_slot(pci->pp.bridge->bus, 0);
}

static int exynos990_hsi2_core_init(struct exynos_pcie *ep)
{
	struct dw_pcie *pci = &ep->pci;
	struct device *dev = pci->dev;
	u32 srst;
	int ret;

	exynos990_hsi2_enable_clocks(ep);
	ret = exynos990_hsi2_phy_init(ep);
	if (ret) {
		dev_err(dev, "Exynos990 PCIe2 PHY init failed: %d\n", ret);
		return ret;
	}
	srst = readl(pci->elbi_base + HSI2_PCIE_SOFT_RESET);
	srst &= ~HSI2_SOFT_PWR_RESET;
	writel(srst, pci->elbi_base + HSI2_PCIE_SOFT_RESET);
	udelay(20);
	srst |= HSI2_SOFT_PWR_RESET;
	writel(srst, pci->elbi_base + HSI2_PCIE_SOFT_RESET);
	mdelay(1);
	writel(0x1, pci->elbi_base + HSI2_PCS_PHY_INIT_RESET);
	mdelay(1);
	writel(0x1, pci->elbi_base + HSI2_PHY_CMN_RESET);
	mdelay(1);
	writel(readl(pci->elbi_base + HSI2_PCIE_QCH_SEL) & ~GENMASK(11, 0),
	       pci->elbi_base + HSI2_PCIE_QCH_SEL);

	return exynos990_pcie_check_dbi(ep);
}

static int exynos990_pcie_set_stage(struct exynos_pcie *ep, unsigned int target)
{
	struct dw_pcie *pci = &ep->pci;
	struct device *dev = pci->dev;
	u32 mux, dbi_gate, ctrl_gate, linkup;
	int ret;

	if (target == ep->stage)
		return 0;

	if (target == 0) {
		if (ep->stage == 1) {
			if (ep->vpcie && ep->vpcie_enabled) {
				ret = regulator_disable(ep->vpcie);
				if (ret)
					return ret;
				ep->vpcie_enabled = false;
			}
			ep->stage = 0;
			dev_info(dev, "Exynos990 %s stage 0: idle\n",
				 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0");
			return 0;
		}

		dev_warn(dev,
			 "Exynos990 %s stage %u cannot be software-reset without untested PHY/CMU teardown; reboot to return to stage 0\n",
			 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0", ep->stage);
		return -EBUSY;
	}

	if (target != ep->stage + 1) {
		dev_warn(dev,
			 "Exynos990 %s stage jump %u -> %u rejected; advance one stage at a time\n",
			 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0",
			 ep->stage, target);
		return -EINVAL;
	}

	switch (target) {
	case 1:
		if (ep->is_exynos990_hsi2 && !ep->resources_ready) {
			ret = exynos990_pcie_acquire_resources(to_platform_device(dev),
							       ep);
			if (ret)
				return ret;
		}
		if (ep->vpcie) {
			ret = regulator_enable(ep->vpcie);
			if (ret) {
				dev_err(dev, "Exynos990 %s stage 1 failed to enable vpcie: %d\n",
					ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0", ret);
				return ret;
			}
			ep->vpcie_enabled = true;
			ep->stage = 1;
			dev_info(dev, "Exynos990 PCIe0 stage 1: vpcie (wlan_power) enabled\n");
		} else {
			ep->stage = 1;
			dev_info(dev, "Exynos990 %s stage 1: no vpcie supply (external power)\n",
				 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0");
		}
		return 0;

	case 2:
		/*
		 * Enable top HSI bus/PCIe clocks before touching pinctrl_hsi2 or
		 * PERST: unlike HSI1 (kept clocked by UFS), HSI2 has no other
		 * active bus-clock consumer at boot.
		 */
		ret = clk_bulk_prepare_enable(ep->num_clks, ep->clks);
		if (ret) {
			dev_err(dev, "Exynos990 %s stage 2 failed to enable CMU clock: %d\n",
				ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0", ret);
			return ret;
		}
		ep->clks_enabled = true;
		ret = pinctrl_select_state(ep->pinctrl, ep->pinctrl_active);
		if (ret) {
			dev_err(dev, "Exynos990 %s stage 2 failed to select active pinctrl: %d\n",
				ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0", ret);
			goto err_stage2_clks;
		}
		if (ep->perst) {
			ret = gpiod_direction_output(ep->perst, 1);
			if (ret) {
				dev_err(dev, "Exynos990 %s stage 2 failed to assert PERST: %d\n",
					ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0", ret);
				goto err_stage2_clks;
			}
		}
		if (ep->is_exynos990_hsi2) {
			unsigned long bus_hz = ep->num_clks > 0 ? clk_get_rate(ep->clks[0].clk) : 0;
			unsigned long pcie_hz = ep->num_clks > 1 ? clk_get_rate(ep->clks[1].clk) : 0;

			ep->stage = 2;
			dev_info(dev,
				 "Exynos990 PCIe2 stage 2: HSI2 top clocks enabled (bus=%lu pcie=%lu), active pinctrl selected, PERST asserted (HSI2 local CMU/PHY sequence pending)\n",
				 bus_hz, pcie_hz);
			return 0;
		}
		exynos990_pcie_enable_clocks(ep);
		mux = readl(ep->cmu_base + HSI1_PCIE_MUX_USER);
		dbi_gate = readl(ep->cmu_base + HSI1_PCIE_DBI_GATE);
		ctrl_gate = readl(ep->cmu_base + HSI1_PCIE_CTRL_APB_GATE);
		linkup = exynos_pcie_readl(pci->elbi_base, PCIE_ELBI_RDLH_LINKUP);
		ep->stage = 2;
		dev_info(dev,
			 "Exynos990 PCIe0 stage 2: HSI1 clocks ungated, active pinctrl selected, PERST asserted (mux=0x%08x dbi_gate=0x%08x ctrl_gate=0x%08x linkup=0x%08x)\n",
			 mux, dbi_gate, ctrl_gate, linkup);
		return 0;

err_stage2_clks:
		clk_bulk_disable_unprepare(ep->num_clks, ep->clks);
		ep->clks_enabled = false;
		return ret;

	case 3:
		if (ep->is_exynos990_hsi2) {
			ret = exynos990_hsi2_core_init(ep);
			if (ret)
				return ret;
			ep->stage = 3;
			dev_info(dev, "Exynos990 PCIe2 stage 3: HSI2 local clocks, Gen4 PHY, DWC reset, DBI live\n");
			return 0;
		}
		ret = exynos990_pcie_phy_init(ep);
		if (ret) {
			dev_err(dev, "Exynos990 PCIe0 stage 3 PHY init failed: %d\n", ret);
			return ret;
		}
		/* Samsung establishes a clean DWC core after PHY calibration. */
		writel(0, pci->elbi_base + EXYNOS990_PCIE_SOFT_CORE_RESET);
		udelay(20);
		writel(1, pci->elbi_base + EXYNOS990_PCIE_SOFT_CORE_RESET);
		/* Keep AXI/APB/PMU clocks ungated during initial link training. */
		writel(readl(pci->elbi_base + EXYNOS990_PCIE_QCH_SEL) &
		       ~GENMASK(11, 0),
		       pci->elbi_base + EXYNOS990_PCIE_QCH_SEL);
		ret = exynos990_pcie_check_dbi(ep);
		if (ret)
			return ret;
		ep->stage = 3;
		dev_info(dev, "Exynos990 PCIe0 stage 3: PHY initialized, DWC core reset, DBI live\n");
		return 0;

	case 4:
		if (ep->host_attempted) {
			dev_warn(dev, "Exynos990 %s stage 4 already attempted; reboot to retry cleanly\n",
				 ep->is_exynos990_hsi2 ? "PCIe2" : "PCIe0");
			return -EBUSY;
		}
		ep->host_attempted = true;
		ret = exynos_add_pcie_port(ep, to_platform_device(dev));
		if (ret)
			return ret;
		ep->host_initialized = true;
		ep->stage = 4;
		exynos990_pcie_log_stage(ep, 4,
					 exynos_pcie_link_up(pci) ?
					 "RC ready and link up (scan deferred)" :
					 "RC ready and link down (scan deferred)");
		return 0;

	case 5:
		ret = dw_pcie_host_scan_bus(&pci->pp);
		if (ret)
			return ret;
		ep->stage = 5;
		exynos990_pcie_log_stage(ep, 5,
					 "bus scanned (resource assign/portdrv deferred)");
		return 0;

	case 6:
		ret = dw_pcie_host_finish_probe(&pci->pp);
		if (ret)
			return ret;
		if (ep->is_exynos990_hsi2 && !ep->hsi2_rp_state) {
			struct pci_dev *rp = exynos990_hsi2_get_root_port(ep);

			if (rp) {
				pci_save_state(rp);
				ep->hsi2_rp_state = pci_store_saved_state(rp);
				rp->state_saved = false;
				pci_dev_put(rp);
			}
		}
		ep->stage = 6;
		exynos990_pcie_log_stage(ep, 6,
					 "resources assigned and devices added (endpoint probe gated)");
		return 0;

	case 7: {
		char msg[64];

		ret = dw_pcie_host_bind_endpoints(&pci->pp);
		if (ret < 0)
			return ret;
		ep->stage = 7;
		scnprintf(msg, sizeof(msg),
			  "endpoint driver bind triggered (matched=%d)", ret);
		exynos990_pcie_log_stage(ep, 7, msg);
		return 0;
	}

	default:
		return -EINVAL;
	}
}

static ssize_t stage_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	unsigned int val;

	mutex_lock(&ep->stage_lock);
	val = ep->stage;
	mutex_unlock(&ep->stage_lock);

	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t stage_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	unsigned int target;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &target);
	if (ret)
		return ret;
	if (target > 7)
		return -EINVAL;

	mutex_lock(&ep->stage_lock);
	ret = exynos990_pcie_set_stage(ep, target);
	mutex_unlock(&ep->stage_lock);

	return ret ? ret : count;
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct dw_pcie *pci = &ep->pci;
	u32 linkup = 0;
	bool has_linkup = false;
	bool link_up = false;
	bool bus_scanned = false;
	ssize_t n;

	mutex_lock(&ep->stage_lock);
	if ((ep->is_exynos990_hsi2 && ep->stage >= 3) ||
	    (!ep->is_exynos990_hsi2 && ep->stage >= 2)) {
		linkup = exynos990_pcie_read_linkup(ep);
		has_linkup = true;
		link_up = exynos_pcie_link_up(pci);
	}
	bus_scanned = pci->pp.bridge && pci->pp.bridge->bus;
	if (has_linkup)
		n = sysfs_emit(buf,
			       "stage=%u vpcie=%d clks=%d irq=%d host_attempted=%d host_init=%d bus_scanned=%d link_up=%d elbi_linkup=0x%08x\n",
			       ep->stage, ep->vpcie_enabled, ep->clks_enabled,
			       ep->irq_requested, ep->host_attempted,
			       ep->host_initialized, bus_scanned, link_up, linkup);
	else
		n = sysfs_emit(buf,
			       "stage=%u vpcie=%d clks=%d irq=%d host_attempted=%d host_init=%d bus_scanned=%d link_up=%d elbi_linkup=n/a\n",
			       ep->stage, ep->vpcie_enabled, ep->clks_enabled,
			       ep->irq_requested, ep->host_attempted,
			       ep->host_initialized, bus_scanned, link_up);
	mutex_unlock(&ep->stage_lock);

	return n;
}

static void exynos990_hsi2_log_elbi_state(struct exynos_pcie *ep, const char *tag)
{
	struct dw_pcie *pci = &ep->pci;

	dev_info(pci->dev,
		 "Exynos990 PCIe2 %s: linkup=0x%08x ltssm_en=0x%08x ldn_rst=0x%08x srst=0x%08x qch=0x%08x\n",
		 tag,
		 exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_ELBI_RDLH_LINKUP),
		 exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_APP_LTSSM_ENABLE),
		 exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_LINKDOWN_RST_CTRL_SEL),
		 exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_SOFT_RESET),
		 exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_QCH_SEL));
}

static void exynos990_hsi2_set_irq2_msi_en(struct exynos_pcie *ep, u32 val)
{
	struct dw_pcie *pci = &ep->pci;

	if (!val) {
		exynos_pcie_writel(pci->elbi_base, 0, HSI2_PCIE_IRQ2_EN);
		if (ep->irq_requested)
			synchronize_irq(pci->pp.irq);
		WRITE_ONCE(ep->hsi2_msi_irq_en, 0);
	} else {
		ep->hsi2_irq_storm_cnt = 0;
		WRITE_ONCE(ep->hsi2_storm_tripped, false);
		WRITE_ONCE(ep->hsi2_msi_irq_en, val);
		smp_wmb();
		exynos_pcie_writel(pci->elbi_base, val, HSI2_PCIE_IRQ2_EN);
	}
}

static ssize_t relink_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct dw_pcie *pci = &ep->pci;
	struct pci_dev *rp = NULL;
	bool rp_got = false;
	u32 saved_irq2_en;
	unsigned int val;
	bool link_up;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val != 1)
		return -EINVAL;

	mutex_lock(&ep->stage_lock);
	if (ep->stage < 4 || !ep->host_initialized) {
		mutex_unlock(&ep->stage_lock);
		return -EBUSY;
	}

	/*
	 * After L0 linkdown (e.g. modem power-off), DBI and APP_LTSSM_ENABLE
	 * writes stall until HSI2 clocks, Gen4 PHY, PCS, and DWC soft power
	 * reset are re-run with PERST asserted, followed by RC/RP re-init.
	 */
	saved_irq2_en = READ_ONCE(ep->hsi2_msi_irq_en);
	exynos990_hsi2_log_elbi_state(ep, "relink-pre");
	if (ep->perst)
		gpiod_set_value_cansleep(ep->perst, 1);
	usleep_range(18000, 20000);
	exynos_pcie_disable_irq_pulse(ep);
	if (ep->irq_requested)
		synchronize_irq(pci->pp.irq);

	ret = exynos990_hsi2_core_init(ep);
	if (ret)
		goto out_unlock;

	exynos990_hsi2_rc_init(ep);
	ret = dw_pcie_setup_rc(&pci->pp);
	if (ret)
		goto out_unlock;

	if (saved_irq2_en)
		exynos990_hsi2_set_irq2_msi_en(ep, saved_irq2_en);

	rp = exynos990_hsi2_get_root_port(ep);
	if (rp) {
		ret = pm_runtime_resume_and_get(&rp->dev);
		if (ret < 0) {
			dev_warn(dev, "PCIe2 relink: RP resume failed (%d)\n",
				 ret);
			ret = -EBUSY;
			goto out_put;
		}
		rp_got = true;
		if (ep->hsi2_rp_state) {
			pci_load_saved_state(rp, ep->hsi2_rp_state);
			pci_restore_state(rp);
		}
	}

	ret = exynos_pcie_start_link(pci);
	if (ret)
		goto out_put;

	ret = dw_pcie_wait_for_link(pci);
	link_up = exynos_pcie_link_up(pci);
	if (link_up && ep->stage >= 5 && pci->pp.bridge && pci->pp.bridge->bus) {
		pci_lock_rescan_remove();
		pci_rescan_bus(pci->pp.bridge->bus);
		pci_unlock_rescan_remove();
		exynos990_pcie_log_stage(ep, ep->stage,
					 "relink: link up (bus rescanned)");
	} else {
		exynos990_pcie_log_stage(ep, ep->stage,
					 link_up ? "relink: link up"
						 : "relink: link down");
	}
out_put:
	if (rp_got)
		pm_runtime_put(&rp->dev);
	pci_dev_put(rp);
out_unlock:
	mutex_unlock(&ep->stage_lock);

	if (ret == -ETIMEDOUT || ret < 0)
		return ret;

	return count;
}

static ssize_t msi_diag_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct dw_pcie *pci = &ep->pci;
	struct dw_pcie_rp *pp = &pci->pp;
	u32 irq0, irq1, irq2, irq0_en, irq1_en, irq2_en;
	u32 addr_lo, addr_hi, intr_en, intr_mask, intr_sts;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	mutex_lock(&ep->stage_lock);
	if (ep->stage < 4 || !ep->host_initialized) {
		mutex_unlock(&ep->stage_lock);
		return -EBUSY;
	}

	irq0 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ0);
	irq1 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ1);
	irq2 = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ2);
	irq0_en = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ0_EN);
	irq1_en = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ1_EN);
	irq2_en = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ2_EN);
	addr_lo = dw_pcie_readl_dbi(pci, PCIE_MSI_ADDR_LO);
	addr_hi = dw_pcie_readl_dbi(pci, PCIE_MSI_ADDR_HI);
	intr_en = dw_pcie_readl_dbi(pci, PCIE_MSI_INTR0_ENABLE);
	intr_mask = dw_pcie_readl_dbi(pci, PCIE_MSI_INTR0_MASK);
	intr_sts = dw_pcie_readl_dbi(pci, PCIE_MSI_INTR0_STATUS);
	mutex_unlock(&ep->stage_lock);

	return sysfs_emit(buf,
			 "use_imsi_rx=%u msi_irq0=%d msi_data=%pad irq=0x%08x/0x%08x/0x%08x en=0x%08x/0x%08x/0x%08x msi_addr=0x%08x:%08x intr_en=0x%08x intr_mask=0x%08x intr_sts=0x%08x\n",
			 pp->use_imsi_rx ? 1U : 0U, pp->msi_irq[0],
			 &pp->msi_data, irq0, irq1, irq2,
			 irq0_en, irq1_en, irq2_en,
			 addr_hi, addr_lo, intr_en, intr_mask, intr_sts);
}

static ssize_t irq2_msi_en_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct dw_pcie *pci = &ep->pci;
	u32 hw_en, en;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	mutex_lock(&ep->stage_lock);
	if (ep->stage < 4 || !ep->host_initialized) {
		mutex_unlock(&ep->stage_lock);
		return -EBUSY;
	}

	en = READ_ONCE(ep->hsi2_msi_irq_en);
	hw_en = exynos_pcie_readl(pci->elbi_base, HSI2_PCIE_IRQ2_EN);
	mutex_unlock(&ep->stage_lock);

	return sysfs_emit(buf,
			  "irq2_msi_en=0x%08x hw_en=0x%08x irq_hits=%d msi_hits=%d storm=%u last_irq2=0x%08x\n",
			  en, hw_en, atomic_read(&ep->hsi2_irq_hits),
			  atomic_read(&ep->hsi2_msi_hits),
			  READ_ONCE(ep->hsi2_storm_tripped) ? 1U : 0U,
			  READ_ONCE(ep->hsi2_last_irq2));
}

static ssize_t irq2_msi_en_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	u32 val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	ret = kstrtou32(buf, 0, &val);
	if (ret)
		return ret;

	mutex_lock(&ep->stage_lock);
	if (ep->stage < 4 || !ep->host_initialized) {
		mutex_unlock(&ep->stage_lock);
		return -EBUSY;
	}

	exynos990_hsi2_set_irq2_msi_en(ep, val);
	mutex_unlock(&ep->stage_lock);

	dev_info(dev, "PCIe2 irq2_msi_en=0x%08x applied\n", val);
	return count;
}

static ssize_t cp_msi_rmem_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	dma_addr_t target;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	mutex_lock(&ep->stage_lock);
	target = ep->hsi2_msi_target;
	mutex_unlock(&ep->stage_lock);

	return sysfs_emit(buf, "%u\n", target ? 1U : 0U);
}

static ssize_t cp_msi_rmem_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct resource res;
	dma_addr_t target;
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!ep->is_exynos990_hsi2)
		return -EOPNOTSUPP;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ep->stage_lock);
	if (ep->stage >= 4 || ep->host_initialized) {
		mutex_unlock(&ep->stage_lock);
		return -EBUSY;
	}

	if (!val) {
		target = 0;
	} else {
		ret = of_reserved_mem_region_to_resource(dev->of_node, 0, &res);
		if (ret) {
			mutex_unlock(&ep->stage_lock);
			return ret;
		}
		if (!resource_size(&res) || upper_32_bits(res.start) ||
		    (res.start & 0xffff)) {
			mutex_unlock(&ep->stage_lock);
			return -EINVAL;
		}
		target = res.start;
	}
	ep->hsi2_msi_target = target;
	mutex_unlock(&ep->stage_lock);

	dev_info(dev, "PCIe2 cp_msi_rmem=%u (target=%pad)\n", val, &target);
	return count;
}

static DEVICE_ATTR(stage, 0600, stage_show, stage_store);
static DEVICE_ATTR(status, 0400, status_show, NULL);
static DEVICE_ATTR(relink, 0200, NULL, relink_store);
static DEVICE_ATTR(msi_diag, 0400, msi_diag_show, NULL);
static DEVICE_ATTR(irq2_msi_en, 0600, irq2_msi_en_show, irq2_msi_en_store);
static DEVICE_ATTR(cp_msi_rmem, 0600, cp_msi_rmem_show, cp_msi_rmem_store);

static struct attribute *exynos990_pcie_attrs[] = {
	&dev_attr_stage.attr,
	&dev_attr_status.attr,
	&dev_attr_relink.attr,
	&dev_attr_msi_diag.attr,
	&dev_attr_irq2_msi_en.attr,
	&dev_attr_cp_msi_rmem.attr,
	NULL,
};

static const struct attribute_group exynos990_pcie_attr_group = {
	.attrs = exynos990_pcie_attrs,
};

static const struct dw_pcie_ops dw_pcie_ops = {
	.read_dbi = exynos_pcie_read_dbi,
	.write_dbi = exynos_pcie_write_dbi,
	.link_up = exynos_pcie_link_up,
	.start_link = exynos_pcie_start_link,
	.stop_link = exynos_pcie_stop_link,
};

static int exynos_pcie_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos_pcie *ep;
	struct device_node *np = dev->of_node;
	int ret;

	ep = devm_kzalloc(dev, sizeof(*ep), GFP_KERNEL);
	if (!ep)
		return -ENOMEM;

	ep->pci.dev = dev;
	ep->pci.ops = &dw_pcie_ops;
	ep->is_exynos990_hsi2 = of_device_is_compatible(np,
							"samsung,exynos990-pcie-hsi2");
	ep->is_exynos990 = of_device_is_compatible(np, "samsung,exynos990-pcie") ||
			  ep->is_exynos990_hsi2;

	if (ep->is_exynos990) {
		mutex_init(&ep->stage_lock);

		/*
		 * Keep PCIe2 (HSI2) stage 0 completely inert at boot: defer
		 * resource acquisition and external-power vpcie handling to
		 * the explicit stage > 0 opt-in path.
		 */
		if (!ep->is_exynos990_hsi2) {
			ret = exynos990_pcie_acquire_resources(pdev, ep);
			if (ret)
				return ret;
		}

		platform_set_drvdata(pdev, ep);
		ret = devm_device_add_group(dev, &exynos990_pcie_attr_group);
		if (ret)
			return ret;

		dev_info(dev, "Exynos990 %s controller bound (stage 0: inert, post-SSH opt-in)\n",
			 ep->is_exynos990_hsi2 ? "PCIe2 (HSI2)" : "PCIe0");
		return 0;
	}

	ret = devm_clk_bulk_get_all_enabled(dev, &ep->clks);
	if (ret < 0)
		return ret;

	ep->phy = devm_of_phy_get(dev, np, NULL);
	if (IS_ERR(ep->phy))
		return PTR_ERR(ep->phy);

	ep->supplies[0].supply = "vdd18";
	ep->supplies[1].supply = "vdd10";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(ep->supplies),
				      ep->supplies);
	if (ret)
		return ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(ep->supplies), ep->supplies);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, ep);

	ret = exynos_add_pcie_port(ep, pdev);
	if (ret < 0)
		goto fail_probe;

	return 0;

fail_probe:
	phy_exit(ep->phy);
	regulator_bulk_disable(ARRAY_SIZE(ep->supplies), ep->supplies);

	return ret;
}

static void exynos_pcie_remove(struct platform_device *pdev)
{
	struct exynos_pcie *ep = platform_get_drvdata(pdev);

	if (ep->is_exynos990) {
		mutex_lock(&ep->stage_lock);
		kfree(ep->hsi2_rp_state);
		ep->hsi2_rp_state = NULL;
		if (ep->host_initialized) {
			dw_pcie_host_deinit(&ep->pci.pp);
			ep->host_initialized = false;
		}
		if (ep->irq_requested) {
			free_irq(ep->pci.pp.irq, ep);
			ep->irq_requested = false;
		}
		if (ep->stage >= 2 && ep->perst)
			gpiod_set_value_cansleep(ep->perst, 1);
		if (ep->clks_enabled) {
			clk_bulk_disable_unprepare(ep->num_clks, ep->clks);
			ep->clks_enabled = false;
		}
		if (ep->vpcie && ep->vpcie_enabled) {
			regulator_disable(ep->vpcie);
			ep->vpcie_enabled = false;
		}
		ep->stage = 0;
		mutex_unlock(&ep->stage_lock);
		return;
	}

	dw_pcie_host_deinit(&ep->pci.pp);
	exynos_pcie_assert_core_reset(ep);
	phy_power_off(ep->phy);
	phy_exit(ep->phy);
	regulator_bulk_disable(ARRAY_SIZE(ep->supplies), ep->supplies);
}

static int exynos_pcie_suspend_noirq(struct device *dev)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);

	if (ep->is_exynos990)
		return 0;

	exynos_pcie_assert_core_reset(ep);
	phy_power_off(ep->phy);
	phy_exit(ep->phy);
	regulator_bulk_disable(ARRAY_SIZE(ep->supplies), ep->supplies);

	return 0;
}

static int exynos_pcie_resume_noirq(struct device *dev)
{
	struct exynos_pcie *ep = dev_get_drvdata(dev);
	struct dw_pcie *pci = &ep->pci;
	struct dw_pcie_rp *pp = &pci->pp;
	int ret;

	if (ep->is_exynos990)
		return 0;

	ret = regulator_bulk_enable(ARRAY_SIZE(ep->supplies), ep->supplies);
	if (ret)
		return ret;

	/* exynos_pcie_host_init controls ep->phy */
	exynos_pcie_host_init(pp);
	dw_pcie_setup_rc(pp);
	exynos_pcie_start_link(pci);
	return dw_pcie_wait_for_link(pci);
}

static const struct dev_pm_ops exynos_pcie_pm_ops = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(exynos_pcie_suspend_noirq,
				  exynos_pcie_resume_noirq)
};

static const struct of_device_id exynos_pcie_of_match[] = {
	{ .compatible = "samsung,exynos5433-pcie", },
	{ .compatible = "samsung,exynos990-pcie", },
	{ .compatible = "samsung,exynos990-pcie-hsi2", },
	{ },
};

/*
 * Shannon 5123 reports PCI_CLASS_NOT_DEFINED (0x000000) during its SPI
 * BOOT stage, causing pdev_resources_assignable() to skip BAR sizing and
 * leave its 1 MiB BAR 0 unassigned. Override only the Endpoint header type
 * so Root Port [144d:a5a5] (PCI_HEADER_TYPE_BRIDGE) is untouched.
 */
static void exynos990_shannon_class_fixup(struct pci_dev *dev)
{
	if (dev->hdr_type != PCI_HEADER_TYPE_NORMAL)
		return;

	pci_info(dev, "overriding Shannon 5123 BOOT class %#08x -> %#08x\n",
		 dev->class, PCI_CLASS_COMMUNICATION_MODEM << 8);
	dev->class = PCI_CLASS_COMMUNICATION_MODEM << 8;
}
DECLARE_PCI_FIXUP_CLASS_EARLY(PCI_VENDOR_ID_SAMSUNG, 0xa5a5,
			      PCI_CLASS_NOT_DEFINED, 8,
			      exynos990_shannon_class_fixup);

static struct platform_driver exynos_pcie_driver = {
	.probe		= exynos_pcie_probe,
	.remove		= exynos_pcie_remove,
	.driver = {
		.name	= "exynos-pcie",
		.of_match_table = exynos_pcie_of_match,
		.pm		= &exynos_pcie_pm_ops,
	},
};
module_platform_driver(exynos_pcie_driver);
MODULE_DESCRIPTION("Samsung Exynos PCIe host controller driver");
MODULE_LICENSE("GPL v2");
MODULE_DEVICE_TABLE(of, exynos_pcie_of_match);
