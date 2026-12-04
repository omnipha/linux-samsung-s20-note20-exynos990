// SPDX-License-Identifier: GPL-2.0-only
/*
 * Backlight driver for Exynos 990 DSIM0 command-mode OLED panels
 * initialized by the bootloader (e.g. Samsung S6E3HAC on c2s).
 *
 * Keeps the bootloader-lit DECON-F / simpledrm scanout untouched and
 * issues MIPI DCS SET_DISPLAY_BRIGHTNESS (0x51, 2-byte big-endian)
 * packets over DSIM0 in the TE-protected command window.
 */

#include <linux/backlight.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <video/mipi_display.h>

#define DECON_GLOBAL_CONTROL		0x0000
#define  DECON_GLOBAL_EN		BIT(1)
#define DECON_HW_SW_TRIG_CONTROL	0x0070
#define  DECON_HW_TRIG_MASK		BIT(4)
#define DECON_PLL_SLEEP_CONTROL		0x0090
#define  DECON_PLL_SLEEP_MASK_OUTIF0	BIT(4)

#define DSIM_INTSRC			0x0050
#define  DSIM_INTSRC_SFR_PH_FIFO_EMPTY	BIT(28)
#define DSIM_PKTHDR			0x0058
#define DSIM_PAYLOAD			0x005C
#define DSIM_FIFOCTRL			0x0068
#define  DSIM_FIFOCTRL_EMPTY_PH_SFR	BIT(10)
#define  DSIM_FIFOCTRL_EMPTY_PL_SFR	BIT(8)
#define DSIM_CMD_CONFIG			0x0080
#define  DSIM_CMD_CONFIG_PKT_GO_EN	BIT(16)

#define DSIM_FIFO_MASK \
	(DSIM_FIFOCTRL_EMPTY_PH_SFR | DSIM_FIFOCTRL_EMPTY_PL_SFR)
#define DSIM_FIFO_TIMEOUT_US		50000

#define EXYNOS990_BL_DEFAULT_MAX	1023
#define EXYNOS990_BL_DEFAULT_LEVEL	410

struct exynos990_dsim_bl {
	struct device *dev;
	void __iomem *dsim;
	void __iomem *decon;
	struct clk_bulk_data *clks;
	int num_clks;
	struct mutex lock;
	struct backlight_device *bd;
	u32 max_brightness;
};

static int exynos990_dsim_bl_wait_fifo(struct exynos990_dsim_bl *bl)
{
	u32 v;

	return readl_poll_timeout(bl->dsim + DSIM_FIFOCTRL, v,
				  (v & DSIM_FIFO_MASK) == DSIM_FIFO_MASK,
				  10, DSIM_FIFO_TIMEOUT_US);
}

static int exynos990_dsim_bl_write_dcs(struct exynos990_dsim_bl *bl,
				       const u8 *data, size_t len)
{
	u32 hdr, pl = 0, cmd_cfg, trig, pll_sleep;
	size_t i;
	int ret;

	if (!len || len > 4)
		return -EINVAL;

	mutex_lock(&bl->lock);

	if (!(readl(bl->decon + DECON_GLOBAL_CONTROL) & DECON_GLOBAL_EN)) {
		ret = 0;
		goto unlock;
	}

	trig = readl(bl->decon + DECON_HW_SW_TRIG_CONTROL);
	if (trig & DECON_HW_TRIG_MASK) {
		ret = 0;
		goto unlock;
	}

	pll_sleep = readl(bl->decon + DECON_PLL_SLEEP_CONTROL);
	writel(pll_sleep | DECON_PLL_SLEEP_MASK_OUTIF0,
	       bl->decon + DECON_PLL_SLEEP_CONTROL);

	writel(DSIM_INTSRC_SFR_PH_FIFO_EMPTY, bl->dsim + DSIM_INTSRC);
	ret = exynos990_dsim_bl_wait_fifo(bl);
	if (ret) {
		dev_err(bl->dev, "DSI FIFO busy before write (FIFOCTRL=0x%08x)\n",
			readl(bl->dsim + DSIM_FIFOCTRL));
		goto restore_sleep;
	}

	for (i = 0; i < len; i++)
		pl |= (u32)data[i] << (8 * i);
	hdr = MIPI_DSI_DCS_LONG_WRITE | ((len & 0xff) << 8);

	cmd_cfg = readl(bl->dsim + DSIM_CMD_CONFIG);
	writel(cmd_cfg | DSIM_CMD_CONFIG_PKT_GO_EN, bl->dsim + DSIM_CMD_CONFIG);
	writel(pl, bl->dsim + DSIM_PAYLOAD);
	writel(hdr, bl->dsim + DSIM_PKTHDR);
	writel(cmd_cfg & ~DSIM_CMD_CONFIG_PKT_GO_EN, bl->dsim + DSIM_CMD_CONFIG);

	ret = exynos990_dsim_bl_wait_fifo(bl);
	if (ret)
		dev_err(bl->dev, "DSI write 0x%02x timeout (FIFOCTRL=0x%08x INTSRC=0x%08x)\n",
			data[0], readl(bl->dsim + DSIM_FIFOCTRL),
			readl(bl->dsim + DSIM_INTSRC));

restore_sleep:
	writel(readl(bl->decon + DECON_PLL_SLEEP_CONTROL) & ~DECON_PLL_SLEEP_MASK_OUTIF0,
	       bl->decon + DECON_PLL_SLEEP_CONTROL);
unlock:
	mutex_unlock(&bl->lock);
	return ret;
}

static int exynos990_dsim_bl_update_status(struct backlight_device *bd)
{
	struct exynos990_dsim_bl *bl = bl_get_data(bd);
	u32 level = backlight_get_brightness(bd);
	u8 cmd[3];

	if (level > bl->max_brightness)
		level = bl->max_brightness;

	cmd[0] = MIPI_DCS_SET_DISPLAY_BRIGHTNESS;
	cmd[1] = (level >> 8) & 0xff;
	cmd[2] = level & 0xff;

	return exynos990_dsim_bl_write_dcs(bl, cmd, sizeof(cmd));
}

static const struct backlight_ops exynos990_dsim_bl_ops = {
	.update_status = exynos990_dsim_bl_update_status,
};

static int exynos990_dsim_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct backlight_properties props = {};
	struct exynos990_dsim_bl *bl;
	u32 max_br = EXYNOS990_BL_DEFAULT_MAX;
	u32 def_br = EXYNOS990_BL_DEFAULT_LEVEL;
	int ret;

	bl = devm_kzalloc(dev, sizeof(*bl), GFP_KERNEL);
	if (!bl)
		return -ENOMEM;

	bl->dev = dev;
	mutex_init(&bl->lock);

	bl->dsim = devm_platform_ioremap_resource_byname(pdev, "dsim");
	if (IS_ERR(bl->dsim))
		return PTR_ERR(bl->dsim);

	bl->decon = devm_platform_ioremap_resource_byname(pdev, "decon");
	if (IS_ERR(bl->decon))
		return PTR_ERR(bl->decon);

	ret = devm_clk_bulk_get_all_enabled(dev, &bl->clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get DPU clocks\n");
	bl->num_clks = ret;

	of_property_read_u32(dev->of_node, "max-brightness", &max_br);
	of_property_read_u32(dev->of_node, "default-brightness-level", &def_br);
	if (!max_br)
		max_br = EXYNOS990_BL_DEFAULT_MAX;
	if (def_br > max_br)
		def_br = max_br;
	bl->max_brightness = max_br;

	props.type = BACKLIGHT_RAW;
	props.max_brightness = max_br;
	props.brightness = def_br;

	bl->bd = devm_backlight_device_register(dev, "panel0-backlight", dev, bl,
						&exynos990_dsim_bl_ops, &props);
	if (IS_ERR(bl->bd))
		return dev_err_probe(dev, PTR_ERR(bl->bd),
				     "failed to register backlight device\n");

	platform_set_drvdata(pdev, bl);
	dev_info(dev, "registered panel0-backlight (max=%u, initial=%u)\n",
		 max_br, def_br);
	return 0;
}

static const struct of_device_id exynos990_dsim_bl_of_match[] = {
	{ .compatible = "samsung,exynos990-dsim-backlight" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos990_dsim_bl_of_match);

static struct platform_driver exynos990_dsim_bl_driver = {
	.probe = exynos990_dsim_bl_probe,
	.driver = {
		.name = "exynos990-dsim-backlight",
		.of_match_table = exynos990_dsim_bl_of_match,
	},
};
module_platform_driver(exynos990_dsim_bl_driver);

MODULE_DESCRIPTION("Exynos 990 DSIM0 DCS backlight driver");
MODULE_LICENSE("GPL");
