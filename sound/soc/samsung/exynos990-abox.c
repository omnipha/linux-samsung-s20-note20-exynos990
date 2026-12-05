// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos 990 ABOX Calliope DSP & UAIF2 ASoC staging driver for Galaxy Note20 Ultra (c2s).
 *
 * Prepared on feature branch (issue #15, not flashed):
 * - Ports the Calliope DSP boot / secure ABOX-GIC SMC / page-table injection
 *   (bypassing the secure write-locked ABOX SysMMU at 0x18e50000) from the
 *   z3s-mainline-linux abox-dsp-boot.c PoC.
 * - Wires the ASoC UAIF2 CPU DAI (0x18c50520) and c2s-cs35l41 machine card
 *   to the already-probing dual CS35L41 speaker amplifiers (3-0040 right,
 *   3-0041 left) on hsi2c@10680000.
 *
 * Remaining blockers before playback can produce audio:
 * 1. Vendor Calliope DSP firmware blobs (calliope_{sram,sram_2,dram,dram_2}.bin
 *    and stock ext-bins AP*_AUDIO_SLSI.bin / SoundBoosterParam.bin) are absent.
 * 2. Calliope IPC backend DAI lifecycle (SIFS0 / RDMA3 / UAIF2 hw_params ->
 *    prepare -> trigger IPC commands over TX/RX mailbox rings) requires the
 *    downstream Samsung ABOX ASoC protocol (not available in mainline).
 */

#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <sound/cs35l41.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

/* EL3 SFR access service for the secure ABOX-GIC (0x18cf1000 / 0x18cf2000). */
#define SMC_CMD_REG			((unsigned long)-101)
#define SMC_REG_CLASS_SFR_W		(0x1UL << 30)
#define SMC_REG_ID_SFR_W(a)		(SMC_REG_CLASS_SFR_W | ((a) >> 2))

/* ABOX SFR registers (base 0x18c50000) */
#define ABOX_SYSPOWER_CTRL		0x0010
#define ABOX_SYSPOWER_STATUS		0x0014
#define ABOX_UAIF2_CTRL0		0x0520
#define ABOX_UAIF2_CTRL1		0x0524

/* ABOX SRAM (0x18d00000) & reserved DRAM (abox_reserved @0xf7fb0000, DSP @0xf8000000) */
#define ABOX_SRAM_PHYS			0x18d00000
#define ABOX_SRAM_SIZE			0x78c00
#define ABOX_DRAM_PHYS			0xf8000000
#define ABOX_DRAM_SIZE			0x2a00000

/* Mailbox rings inside DSP DRAM */
#define IPC_RX_OFF			0x868000
#define Q_CMD_IDX_S			0x00
#define Q_CMD_IDX_E			0x04
#define Q_CMD_ELEM			0x08
#define MSG_CMD_SZ			56

/* Secure ABOX-GICv2 physical registers */
#define ABOX_GICD_PHYS			0x18cf1000
#define ABOX_GICC_PHYS			0x18cf2000
#define GIC_DIST_CTRL			0x000
#define GIC_CPU_CTRL			0x00
#define GIC_CPU_PRIMASK			0x04

/* PMU CA32 core power/enable offsets (system-controller@15860000) */
#define PMU_CORE0_POWER			0x3180
#define PMU_CORE0_ENABLE		0x31a0
#define PMU_CORE1_POWER			0x3200
#define PMU_CORE1_ENABLE		0x3220

#define C2S_BUF_MAX			SZ_64K
#define C2S_PERIOD_MIN			1024
#define C2S_PERIOD_MAX			4096

struct exynos990_abox_fw {
	const char *name;
	bool is_dram;
	u32 offset;
};

static const struct exynos990_abox_fw exynos990_abox_fw_table[] = {
	{ "calliope_sram.bin",   false, 0x00000 },
	{ "calliope_sram_2.bin", false, 0x32000 },
	{ "calliope_dram.bin",   true,  0x000000 },
	{ "calliope_dram_2.bin", true,  0x280000 },
};

static const char * const exynos990_abox_clk_names[] = {
	"bus", "audif", "cnt", "uaif2",
};

struct exynos990_abox {
	struct device *dev;
	void __iomem *sfr;
	void __iomem *sram;
	void *dram;
	struct regmap *pmu;
	struct clk_bulk_data clks[ARRAY_SIZE(exynos990_abox_clk_names)];
	bool dsp_running;
	struct snd_soc_card card;
	struct snd_soc_dai_link link;
	struct snd_soc_dai_link_component cpu;
	struct snd_soc_dai_link_component platform;
	struct snd_soc_dai_link_component codecs[2];
};

static struct exynos990_abox *abox_from_dev(struct device *dev)
{
	return container_of((struct snd_soc_card *)dev_get_drvdata(dev),
			    struct exynos990_abox, card);
}

static unsigned long abox_smc_write(phys_addr_t addr, u32 val)
{
	struct arm_smccc_res res;

	arm_smccc_smc(SMC_CMD_REG, SMC_REG_ID_SFR_W(addr), val, 0,
		      0, 0, 0, 0, &res);
	return res.a0;
}

static void abox_inject_l1_remap(void __iomem *sram)
{
	static const u32 remap_code[] = {
		0xe3a00c08,	/* mov   r0, #0x800            */
		0xe301182a,	/* movw  r1, #0x82a            */
		0xe7992100,	/* ldr   r2, [r9, r0, lsl #2]  */
		0xe2023003,	/* and   r3, r2, #3            */
		0xe3530002,	/* cmp   r3, #2 (section)      */
		0x1a000002,	/* bne   +2                    */
		0xe2822478,	/* add   r2, r2, #0x78000000   */
		0xe7892100,	/* str   r2, [r9, r0, lsl #2]  */
		0xea00000b,	/* b     next                  */
		0xe3530001,	/* cmp   r3, #1 (L2 table)     */
		0x1a000009,	/* bne   next                  */
		0xe3c240ff,	/* bic   r4, r2, #0xff         */
		0xe3c44c03,	/* bic   r4, r4, #0x300        */
		0xe3a05000,	/* mov   r5, #0                */
		0xe7946105,	/* ldr   r6, [r4, r5, lsl #2]  */
		0xe2167003,	/* ands  r7, r6, #3            */
		0x12866478,	/* addne r6, r6, #0x78000000   */
		0x17846105,	/* strne r6, [r4, r5, lsl #2]  */
		0xe2855001,	/* add   r5, r5, #1            */
		0xe3550c01,	/* cmp   r5, #256              */
		0x3afffff8,	/* blo   L2 loop               */
		0xe2800001,	/* add   r0, r0, #1            */
		0xe1500001,	/* cmp   r0, r1                */
		0x3affffe9,	/* blo   L1 loop               */
		0xe28dd004,	/* add   sp, sp, #4            */
		0xe8bd8ff0,	/* pop   {r4-r9,sl,fp,pc}      */
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(remap_code); i++)
		writel(remap_code[i], sram + 0x10000 + i * 4);
	writel(0xea0035b6, sram + 0x2920);	/* b 0x10000 */
	wmb();
}

static int abox_load_firmware(struct exynos990_abox *a)
{
	const struct firmware *fw;
	unsigned int i;
	int ret;

	memset_io(a->sram, 0, ABOX_SRAM_SIZE);
	memset(a->dram, 0, ABOX_DRAM_SIZE);

	for (i = 0; i < ARRAY_SIZE(exynos990_abox_fw_table); i++) {
		const struct exynos990_abox_fw *e = &exynos990_abox_fw_table[i];

		ret = firmware_request_nowarn(&fw, e->name, a->dev);
		if (ret)
			return ret;

		if (e->is_dram) {
			if (e->offset + fw->size > ABOX_DRAM_SIZE) {
				release_firmware(fw);
				return -EINVAL;
			}
			memcpy(a->dram + e->offset, fw->data, fw->size);
		} else {
			if (e->offset + fw->size > ABOX_SRAM_SIZE) {
				release_firmware(fw);
				return -EINVAL;
			}
			memcpy_toio(a->sram + e->offset, fw->data, fw->size);
		}
		release_firmware(fw);
	}
	wmb();
	return 0;
}

static u32 abox_poll_boot_done(struct exynos990_abox *a, unsigned int timeout_ms)
{
	unsigned int elapsed;

	for (elapsed = 0; elapsed < timeout_ms; elapsed += 20) {
		u32 rx_s, rx_e, idx;

		msleep(20);
		rmb();
		rx_s = READ_ONCE(*(u32 *)(a->dram + IPC_RX_OFF + Q_CMD_IDX_S));
		rx_e = READ_ONCE(*(u32 *)(a->dram + IPC_RX_OFF + Q_CMD_IDX_E));
		idx = rx_s;
		while (idx != rx_e && idx < 128) {
			u32 off = IPC_RX_OFF + Q_CMD_ELEM + idx * MSG_CMD_SZ;
			u32 id = READ_ONCE(*(u32 *)(a->dram + off + 0));
			u32 cmd = READ_ONCE(*(u32 *)(a->dram + off + 4));
			u32 ver = READ_ONCE(*(u32 *)(a->dram + off + 16));

			if (id == 1 && cmd == 3)
				return ver ? ver : 0xffffffff;
			idx = (idx + 1) % 128;
		}
	}
	return 0;
}

static void abox_set_ca32_cores(struct exynos990_abox *a, bool on)
{
	u32 val = on ? BIT(0) : 0;

	if (on) {
		regmap_update_bits(a->pmu, PMU_CORE0_POWER, BIT(0), val);
		regmap_update_bits(a->pmu, PMU_CORE1_POWER, BIT(0), val);
		udelay(100);
		regmap_update_bits(a->pmu, PMU_CORE0_ENABLE, BIT(0), val);
		regmap_update_bits(a->pmu, PMU_CORE1_ENABLE, BIT(0), val);
	} else {
		regmap_update_bits(a->pmu, PMU_CORE0_ENABLE, BIT(0), val);
		regmap_update_bits(a->pmu, PMU_CORE1_ENABLE, BIT(0), val);
		regmap_update_bits(a->pmu, PMU_CORE0_POWER, BIT(0), val);
		regmap_update_bits(a->pmu, PMU_CORE1_POWER, BIT(0), val);
	}
}

static int abox_boot_dsp(struct exynos990_abox *a)
{
	u32 st, ver;
	int ret;

	writel(1, a->sfr + ABOX_SYSPOWER_CTRL);
	ret = readl_poll_timeout(a->sfr + ABOX_SYSPOWER_STATUS, st, st & 1,
				 10, 10000);
	if (ret)
		return ret;

	ret = abox_load_firmware(a);
	if (ret)
		return ret;

	abox_smc_write(ABOX_GICC_PHYS + GIC_CPU_PRIMASK, 0xff);
	abox_smc_write(ABOX_GICD_PHYS + GIC_DIST_CTRL, 0x3);
	abox_smc_write(ABOX_GICC_PHYS + GIC_CPU_CTRL, 0x3);
	abox_inject_l1_remap(a->sram);
	abox_set_ca32_cores(a, true);

	ver = abox_poll_boot_done(a, 500);
	if (!ver) {
		abox_set_ca32_cores(a, false);
		return -ETIMEDOUT;
	}

	dev_info(a->dev, "Calliope DSP booted (version=%#x)\n", ver);
	a->dsp_running = true;
	return 0;
}

/* ---------------- ASoC Platform + UAIF2 CPU DAI (staging) ---------------- */

static const struct snd_pcm_hardware exynos990_abox_pcm_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = C2S_BUF_MAX,
	.period_bytes_min = C2S_PERIOD_MIN,
	.period_bytes_max = C2S_PERIOD_MAX,
	.periods_min = 2,
	.periods_max = C2S_BUF_MAX / C2S_PERIOD_MIN,
};

static int exynos990_abox_pcm_open(struct snd_soc_component *c,
				   struct snd_pcm_substream *ss)
{
	struct exynos990_abox *a = abox_from_dev(c->dev);

	if (!a->dsp_running) {
		dev_err_once(a->dev,
			     "ABOX playback blocked: Calliope DSP firmware & IPC backend missing\n");
		return -EOPNOTSUPP;
	}
	snd_soc_set_runtime_hwparams(ss, &exynos990_abox_pcm_hw);
	return 0;
}

static int exynos990_abox_pcm_trigger(struct snd_soc_component *c,
				      struct snd_pcm_substream *ss, int cmd)
{
	struct exynos990_abox *a = abox_from_dev(c->dev);

	/* Calliope IPC for SIFS0/RDMA3/UAIF2 back-end lifecycle is not yet implemented. */
	dev_err_once(a->dev,
		     "ABOX trigger unimplemented: missing Calliope SIFS0/RDMA3/UAIF2 IPC\n");
	return -EOPNOTSUPP;
}

static const struct snd_soc_component_driver exynos990_abox_component = {
	.name = "exynos990-abox",
	.open = exynos990_abox_pcm_open,
	.trigger = exynos990_abox_pcm_trigger,
};

static int exynos990_uaif2_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBP_CFP)
		return -EINVAL;
	if ((fmt & SND_SOC_DAIFMT_FORMAT_MASK) != SND_SOC_DAIFMT_DSP_A)
		return -EINVAL;
	return 0;
}

static const struct snd_soc_dai_ops exynos990_uaif2_ops = {
	.set_fmt = exynos990_uaif2_set_fmt,
};

static struct snd_soc_dai_driver exynos990_uaif2_dai = {
	.name = "exynos990-abox-uaif2",
	.playback = {
		.stream_name = "UAIF2 Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &exynos990_uaif2_ops,
};

static int c2s_link_hw_params(struct snd_pcm_substream *ss,
			      struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(ss);
	unsigned int bclk = params_rate(params) * 2 * params_width(params);
	struct snd_soc_dai *codec;
	int i, ret;

	for_each_rtd_codec_dais(rtd, i, codec) {
		unsigned int slot = (i == 0) ? 1 : 0; /* @40 right, @41 left */

		ret = snd_soc_component_set_sysclk(codec->component,
						   CS35L41_CLKID_SCLK, 0,
						   bclk, SND_SOC_CLOCK_IN);
		if (ret)
			return ret;
		ret = snd_soc_dai_set_sysclk(codec, CS35L41_CLKID_SCLK, bclk,
					     SND_SOC_CLOCK_IN);
		if (ret)
			return ret;
		ret = snd_soc_dai_set_channel_map(codec, 0, NULL, 1, &slot);
		if (ret)
			return ret;
	}
	return 0;
}

static const struct snd_soc_ops c2s_link_ops = {
	.hw_params = c2s_link_hw_params,
};

static int exynos990_abox_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos990_abox *a;
	unsigned int i;
	int ret;

	a = devm_kzalloc(dev, sizeof(*a), GFP_KERNEL);
	if (!a)
		return -ENOMEM;
	a->dev = dev;

	a->sfr = devm_platform_ioremap_resource_byname(pdev, "sfr");
	if (IS_ERR(a->sfr))
		return PTR_ERR(a->sfr);

	a->sram = devm_ioremap(dev, ABOX_SRAM_PHYS, ABOX_SRAM_SIZE);
	if (!a->sram)
		return -ENOMEM;

	a->dram = memremap(ABOX_DRAM_PHYS, ABOX_DRAM_SIZE, MEMREMAP_WC);
	if (!a->dram)
		return -ENOMEM;

	a->pmu = syscon_regmap_lookup_by_compatible("samsung,exynos990-pmu");
	if (IS_ERR(a->pmu)) {
		ret = PTR_ERR(a->pmu);
		goto err_unmap;
	}

	for (i = 0; i < ARRAY_SIZE(exynos990_abox_clk_names); i++)
		a->clks[i].id = exynos990_abox_clk_names[i];
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(a->clks), a->clks);
	if (ret)
		goto err_unmap;

	pm_runtime_enable(dev);
	ret = pm_runtime_resume_and_get(dev);
	if (ret < 0)
		goto err_pm;

	ret = clk_bulk_prepare_enable(ARRAY_SIZE(a->clks), a->clks);
	if (ret)
		goto err_pm_put;

	ret = abox_boot_dsp(a);
	if (ret)
		dev_warn(dev, "Calliope DSP boot incomplete (%d); registering staging card only\n",
			 ret);

	platform_set_drvdata(pdev, &a->card);

	ret = devm_snd_soc_register_component(dev, &exynos990_abox_component,
					      &exynos990_uaif2_dai, 1);
	if (ret)
		goto err_clk;

	a->cpu.dai_name = exynos990_uaif2_dai.name;
	a->cpu.name = dev_name(dev);
	a->platform.name = dev_name(dev);
	for (i = 0; i < 2; i++) {
		a->codecs[i].of_node = of_parse_phandle(dev->of_node,
							"samsung,amplifiers", i);
		if (!a->codecs[i].of_node) {
			ret = -EINVAL;
			goto err_codecs;
		}
		a->codecs[i].dai_name = "cs35l41-pcm";
	}
	a->link.name = "c2s Speaker";
	a->link.stream_name = "c2s Speaker";
	a->link.cpus = &a->cpu;
	a->link.num_cpus = 1;
	a->link.platforms = &a->platform;
	a->link.num_platforms = 1;
	a->link.codecs = a->codecs;
	a->link.num_codecs = 2;
	a->link.dai_fmt = SND_SOC_DAIFMT_DSP_A | SND_SOC_DAIFMT_IB_NF |
			  SND_SOC_DAIFMT_CBC_CFC;
	a->link.ops = &c2s_link_ops;
	a->link.playback_only = 1;

	a->card.name = "c2s-cs35l41";
	a->card.driver_name = "exynos990-abox";
	a->card.owner = THIS_MODULE;
	a->card.dev = dev;
	a->card.dai_link = &a->link;
	a->card.num_links = 1;

	ret = devm_snd_soc_register_card(dev, &a->card);
err_codecs:
	for (i = 0; i < 2; i++)
		of_node_put(a->codecs[i].of_node);
	if (ret)
		goto err_clk;

	return 0;

err_clk:
	clk_bulk_disable_unprepare(ARRAY_SIZE(a->clks), a->clks);
err_pm_put:
	pm_runtime_put(dev);
err_pm:
	pm_runtime_disable(dev);
err_unmap:
	memunmap(a->dram);
	return ret;
}

static void exynos990_abox_remove(struct platform_device *pdev)
{
	struct exynos990_abox *a = abox_from_dev(&pdev->dev);

	if (a->dsp_running)
		abox_set_ca32_cores(a, false);
	clk_bulk_disable_unprepare(ARRAY_SIZE(a->clks), a->clks);
	pm_runtime_put(&pdev->dev);
	pm_runtime_disable(&pdev->dev);
	memunmap(a->dram);
}

static const struct of_device_id exynos990_abox_of_match[] = {
	{ .compatible = "samsung,exynos990-abox-c2s" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos990_abox_of_match);

static struct platform_driver exynos990_abox_driver = {
	.probe = exynos990_abox_probe,
	.remove = exynos990_abox_remove,
	.driver = {
		.name = "exynos990-abox",
		.of_match_table = exynos990_abox_of_match,
	},
};
module_platform_driver(exynos990_abox_driver);

MODULE_DESCRIPTION("Exynos 990 ABOX Calliope DSP and UAIF2 CS35L41 staging driver");
MODULE_LICENSE("GPL");
