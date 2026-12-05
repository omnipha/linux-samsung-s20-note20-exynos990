// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos 990 ABOX DSP-less UAIF2 -> dual CS35L41 playback driver for c2s.
 *
 * Boot-safe design:
 * - Does not modify CMU_AUD clk_regs at boot and performs zero ABOX SFR
 *   MMIO accesses during probe(); only registers the ALSA card + debugfs.
 * - On demand (speaker-test / aplay / debugfs), brings up AUD runtime PM +
 *   verified AUD clocks (bus, audif, cnt), clears DYN_CLOCK_OFF, disables
 *   Q-channel handshake, asserts ABOX_SYSPOWER_CTRL, configures UAIF2 +
 *   RDMA0 (buffer in abox_reserved@0xf8000000 via dma_declare_coherent_memory),
 *   and polls RDMA0_STATUS via hrtimer.
 */

#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-map-ops.h>
#include <linux/dma-mapping.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <sound/cs35l41.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define ABOX_VERSION		0x0004
#define ABOX_SYSPOWER_CTRL	0x0010
#define ABOX_SYSPOWER_STATUS	0x0014
#define ABOX_DYN_CLOCK_OFF	0x0030
#define ABOX_QCHANNEL_DISABLE	0x0038
#define ABOX_ROUTE_CTRL0	0x0040
#define ABOX_SPUS_SBANK_RDMA0	0x0220

#define ABOX_UAIF2_CTRL0	0x0520
#define ABOX_UAIF2_CTRL1	0x0524
#define ABOX_UAIF2_STATUS	0x052c
#define UAIF_SPK_ENABLE		BIT(0)
#define UAIF_MODE_MASTER	BIT(2)

#define RDMA0_BASE		0x1000
#define RDMA_CTRL0		0x00
#define RDMA_BUF_STR		0x08
#define RDMA_BUF_END		0x0c
#define RDMA_BUF_OFFSET		0x10
#define RDMA_STR_POINT		0x14
#define RDMA_VOL_FACTOR		0x18
#define RDMA_STATUS		0x30
#define RDMA_ENABLE		BIT(0)
#define RDMA_PROGRESS		BIT(31)

#define CMU_MUX_UAIF2		0x1014
#define CMU_DIV_UAIF2		0x1834
#define CMU_GAT_UAIF2		0x2028
#define CMU_DIV_BUSY		BIT(16)

#define ABOX_DMA_RESV_PHYS	0xf8000000ULL
#define ABOX_DMA_RESV_SIZE	SZ_128K
#define C2S_RATE		48000
#define C2S_BUF_MAX		SZ_64K
#define C2S_PERIOD_MIN		1024
#define C2S_PERIOD_MAX		4096

static unsigned int vol_factor = 0x200000;
module_param(vol_factor, uint, 0644);
static unsigned int route_shift = 8;
module_param(route_shift, uint, 0644);
static unsigned int route_val = 2;
module_param(route_val, uint, 0644);
static unsigned int right_slot = 1;
module_param(right_slot, uint, 0644);
static unsigned int left_slot;
module_param(left_slot, uint, 0644);

struct exynos990_abox {
	struct device *dev;
	void __iomem *abox;
	void __iomem *cmu;
	struct clk *audif;
	struct clk_bulk_data clks[3];
	bool hw_active;
	struct snd_pcm_substream *substream;
	struct hrtimer timer;
	ktime_t period_ns;
	snd_pcm_uframes_t last_period;
	unsigned int fmt;
	bool dma_resv_ok;
	bool logged_dma;
	struct dentry *dbg;
	struct snd_soc_card card;
	struct snd_soc_dai_link link;
	struct snd_soc_dai_link_component cpu;
	struct snd_soc_dai_link_component platform;
	struct snd_soc_dai_link_component codecs[2];
	struct snd_soc_codec_conf conf[2];
};

static const char * const abox_clk_names[] = { "bus", "audif", "cnt" };

static struct exynos990_abox *abox_from_dev(struct device *dev)
{
	return container_of((struct snd_soc_card *)dev_get_drvdata(dev),
			    struct exynos990_abox, card);
}

static int cmu_div_set(void __iomem *reg, u32 ratio)
{
	u32 val;

	writel((readl(reg) & ~0x1ff) | (ratio & 0x1ff), reg);
	return readl_poll_timeout_atomic(reg, val, !(val & CMU_DIV_BUSY), 1, 1000);
}

static int abox_ensure_hw_up(struct exynos990_abox *a)
{
	u32 st;
	int ret;

	if (!a->hw_active) {
		ret = pm_runtime_resume_and_get(a->dev);
		if (ret < 0)
			return ret;
		ret = clk_bulk_prepare_enable(ARRAY_SIZE(a->clks), a->clks);
		if (ret) {
			pm_runtime_put(a->dev);
			return ret;
		}
		a->hw_active = true;
	}

	writel(0x0, a->abox + ABOX_DYN_CLOCK_OFF);
	writel(0xffffffff, a->abox + ABOX_QCHANNEL_DISABLE);
	readl(a->abox + ABOX_QCHANNEL_DISABLE);

	writel(1, a->abox + ABOX_SYSPOWER_CTRL);
	ret = readl_poll_timeout(a->abox + ABOX_SYSPOWER_STATUS, st, st & 1,
				 10, 10000);
	if (ret)
		dev_warn(a->dev, "SYSPOWER_STATUS poll timeout (%#x)\n", st);
	return 0;
}

/* ---------------- PCM on RDMA0 ---------------- */

static const struct snd_pcm_hardware abox_pcm_hw = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_MMAP |
		SNDRV_PCM_INFO_MMAP_VALID | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = C2S_RATE,
	.rate_max = C2S_RATE,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = C2S_BUF_MAX,
	.period_bytes_min = C2S_PERIOD_MIN,
	.period_bytes_max = C2S_PERIOD_MAX,
	.periods_min = 2,
	.periods_max = C2S_BUF_MAX / C2S_PERIOD_MIN,
};

static snd_pcm_uframes_t abox_hw_pointer(struct exynos990_abox *a,
					 struct snd_pcm_runtime *rt)
{
	u32 st = readl(a->abox + RDMA0_BASE + RDMA_STATUS);
	size_t buffer = frames_to_bytes(rt, rt->buffer_size);
	size_t period = frames_to_bytes(rt, rt->period_size);
	size_t off, pos;

	if (!(st & RDMA_PROGRESS) || !period || !buffer)
		return 0;

	if (!a->logged_dma && (st & 0xfffffff)) {
		a->logged_dma = true;
		dev_info(a->dev, "first DMA transfer: RDMA0_STATUS=%#x\n", st);
	}

	off = ((st >> 12) & 0xffff) << 4;
	off -= off % period;
	pos = off + ((st & 0xfff) << 4);
	return bytes_to_frames(rt, pos % buffer);
}

static enum hrtimer_restart abox_timer_fn(struct hrtimer *t)
{
	struct exynos990_abox *a = container_of(t, struct exynos990_abox, timer);
	struct snd_pcm_substream *ss = READ_ONCE(a->substream);
	snd_pcm_uframes_t pos, per;

	if (!ss)
		return HRTIMER_NORESTART;

	pos = abox_hw_pointer(a, ss->runtime);
	per = pos / ss->runtime->period_size;
	if (per != a->last_period) {
		a->last_period = per;
		snd_pcm_period_elapsed(ss);
	}
	hrtimer_forward_now(t, a->period_ns);
	return HRTIMER_RESTART;
}

static int abox_pcm_open(struct snd_soc_component *c, struct snd_pcm_substream *ss)
{
	struct exynos990_abox *a = abox_from_dev(c->dev);
	int ret;

	if (ss->stream != SNDRV_PCM_STREAM_PLAYBACK)
		return -EINVAL;
	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;
	snd_soc_set_runtime_hwparams(ss, &abox_pcm_hw);
	ret = snd_pcm_hw_constraint_step(ss->runtime, 0,
					 SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 16);
	if (ret < 0)
		return ret;
	ret = snd_pcm_hw_constraint_step(ss->runtime, 0,
					 SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 16);
	if (ret < 0)
		return ret;
	a->substream = NULL;
	return 0;
}

static int abox_pcm_prepare(struct snd_soc_component *c, struct snd_pcm_substream *ss)
{
	struct exynos990_abox *a = abox_from_dev(c->dev);
	struct snd_pcm_runtime *rt = ss->runtime;
	void __iomem *r = a->abox + RDMA0_BASE;
	u32 str = (u32)rt->dma_addr, ctrl0, val, mask;
	int ret;

	if (rt->dma_addr >> 32 || (str & 0xf))
		return -EINVAL;

	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	writel(readl(r + RDMA_CTRL0) & ~RDMA_ENABLE, r + RDMA_CTRL0);
	readl_poll_timeout(r + RDMA_STATUS, val, !(val & RDMA_PROGRESS), 100, 20000);

	writel((readl(a->abox + ABOX_SPUS_SBANK_RDMA0) & ~GENMASK(29, 20)) |
	       (512 << 16), a->abox + ABOX_SPUS_SBANK_RDMA0);
	writel(min(vol_factor, 0x800000u), r + RDMA_VOL_FACTOR);
	writel(str, r + RDMA_BUF_STR);
	writel(str + frames_to_bytes(rt, rt->buffer_size), r + RDMA_BUF_END);
	writel(str, r + RDMA_STR_POINT);
	writel(frames_to_bytes(rt, rt->period_size), r + RDMA_BUF_OFFSET);
	ctrl0 = (8 << 19) | BIT(5) | (0x09 << 8);
	writel(ctrl0, r + RDMA_CTRL0);

	mask = 0xfU << route_shift;
	val = readl(a->abox + ABOX_ROUTE_CTRL0);
	writel((val & ~mask) | ((route_val & 0xfU) << route_shift),
	       a->abox + ABOX_ROUTE_CTRL0);

	a->period_ns = ns_to_ktime(div_u64((u64)rt->period_size * NSEC_PER_SEC,
					   rt->rate) / 2);
	a->last_period = 0;
	a->logged_dma = false;
	dev_info(a->dev, "prepare dma=%pad buf=%zu per=%zu route0=%#x sbank=%#x\n",
		 &rt->dma_addr, frames_to_bytes(rt, rt->buffer_size),
		 frames_to_bytes(rt, rt->period_size),
		 readl(a->abox + ABOX_ROUTE_CTRL0),
		 readl(a->abox + ABOX_SPUS_SBANK_RDMA0));
	return 0;
}

static int abox_pcm_trigger(struct snd_soc_component *c,
			    struct snd_pcm_substream *ss, int cmd)
{
	struct exynos990_abox *a = abox_from_dev(c->dev);
	void __iomem *r = a->abox + RDMA0_BASE;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		WRITE_ONCE(a->substream, ss);
		writel(readl(r + RDMA_CTRL0) | RDMA_ENABLE, r + RDMA_CTRL0);
		hrtimer_start(&a->timer, a->period_ns, HRTIMER_MODE_REL);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		writel(readl(r + RDMA_CTRL0) & ~RDMA_ENABLE, r + RDMA_CTRL0);
		WRITE_ONCE(a->substream, NULL);
		hrtimer_try_to_cancel(&a->timer);
		return 0;
	}
	return -EINVAL;
}

static snd_pcm_uframes_t abox_pcm_pointer(struct snd_soc_component *c,
					  struct snd_pcm_substream *ss)
{
	return abox_hw_pointer(abox_from_dev(c->dev), ss->runtime);
}

static int abox_pcm_close(struct snd_soc_component *c, struct snd_pcm_substream *ss)
{
	hrtimer_cancel(&abox_from_dev(c->dev)->timer);
	return 0;
}

static int abox_pcm_new(struct snd_soc_component *c, struct snd_soc_pcm_runtime *rtd)
{
	snd_pcm_set_managed_buffer_all(rtd->pcm, SNDRV_DMA_TYPE_DEV, c->dev,
				       C2S_BUF_MAX, C2S_BUF_MAX);
	return 0;
}

static const struct snd_soc_component_driver abox_component = {
	.name = "exynos990-abox",
	.open = abox_pcm_open,
	.close = abox_pcm_close,
	.prepare = abox_pcm_prepare,
	.trigger = abox_pcm_trigger,
	.pointer = abox_pcm_pointer,
	.pcm_new = abox_pcm_new,
};

/* ---------------- UAIF2 CPU DAI ---------------- */

static int abox_uaif2_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct exynos990_abox *a = abox_from_dev(dai->dev);

	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBP_CFP)
		return -EINVAL;
	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_DSP_A:
	case SND_SOC_DAIFMT_I2S:
		break;
	default:
		return -EINVAL;
	}
	a->fmt = fmt;
	return 0;
}

static int abox_uaif2_hw_params(struct snd_pcm_substream *ss,
				struct snd_pcm_hw_params *p,
				struct snd_soc_dai *dai)
{
	struct exynos990_abox *a = abox_from_dev(dai->dev);
	unsigned int width = params_width(p);
	unsigned int inv = a->fmt & SND_SOC_DAIFMT_INV_MASK;
	unsigned int bclk = params_rate(p) * 2 * width;
	unsigned long audif_hz = clk_get_rate(a->audif);
	u32 div, c1;
	int ret;

	if (!audif_hz || !bclk || width != 16)
		return -EINVAL;

	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	/* Select dout_aud_audif (0) and ungate UAIF2 if needed. */
	writel(readl(a->cmu + CMU_MUX_UAIF2) & ~0x3, a->cmu + CMU_MUX_UAIF2);
	writel(readl(a->cmu + CMU_GAT_UAIF2) | BIT(21), a->cmu + CMU_GAT_UAIF2);

	div = DIV_ROUND_CLOSEST_ULL(audif_hz, bclk);
	if (!div)
		div = 1;
	ret = cmu_div_set(a->cmu + CMU_DIV_UAIF2, div - 1);
	if (ret)
		return ret;

	c1 = (0x09 << 24) | (1 << 18) | ((width - 1) << 12);
	if ((a->fmt & SND_SOC_DAIFMT_FORMAT_MASK) == SND_SOC_DAIFMT_DSP_A)
		c1 |= BIT(22) | ((width - 1) << 6) | (width - 1);
	if (inv == SND_SOC_DAIFMT_NB_NF || inv == SND_SOC_DAIFMT_NB_IF)
		c1 |= BIT(23);
	if (inv == SND_SOC_DAIFMT_NB_IF || inv == SND_SOC_DAIFMT_IB_IF)
		c1 |= BIT(21);

	writel(c1, a->abox + ABOX_UAIF2_CTRL1);
	writel((readl(a->abox + ABOX_UAIF2_CTRL0) & ~0x7) | UAIF_MODE_MASTER,
	       a->abox + ABOX_UAIF2_CTRL0);
	dev_info(a->dev, "UAIF2 audif=%lu bclk=%u div=%u CTRL1=%#x\n",
		 audif_hz, bclk, div, c1);
	return 0;
}

static int abox_uaif2_trigger(struct snd_pcm_substream *ss, int cmd,
			      struct snd_soc_dai *dai)
{
	struct exynos990_abox *a = abox_from_dev(dai->dev);
	u32 c0 = readl(a->abox + ABOX_UAIF2_CTRL0);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		writel(c0 | UAIF_SPK_ENABLE, a->abox + ABOX_UAIF2_CTRL0);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		writel(c0 & ~UAIF_SPK_ENABLE, a->abox + ABOX_UAIF2_CTRL0);
		return 0;
	}
	return -EINVAL;
}

static const struct snd_soc_dai_ops abox_uaif2_ops = {
	.set_fmt = abox_uaif2_set_fmt,
	.hw_params = abox_uaif2_hw_params,
	.trigger = abox_uaif2_trigger,
};

static struct snd_soc_dai_driver abox_uaif2_dai = {
	.name = "exynos990-abox-uaif2",
	.playback = {
		.stream_name = "UAIF2 Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &abox_uaif2_ops,
};

/* ---------------- machine: UAIF2 -> 2 x CS35L41 ---------------- */

static int c2s_link_hw_params(struct snd_pcm_substream *ss,
			      struct snd_pcm_hw_params *p)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(ss);
	unsigned int bclk = params_rate(p) * 2 * params_width(p);
	struct snd_soc_dai *codec;
	int i, ret;

	for_each_rtd_codec_dais(rtd, i, codec) {
		unsigned int slot = (i == 0) ? right_slot : left_slot;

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

static int abox_state_show(struct seq_file *s, void *unused)
{
	struct exynos990_abox *a = s->private;
	int ret;

	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	seq_printf(s, "ABOX_VERSION:     %#010x\n", readl(a->abox + ABOX_VERSION));
	seq_printf(s, "SYSPOWER_CTRL:    %#010x\n", readl(a->abox + ABOX_SYSPOWER_CTRL));
	seq_printf(s, "SYSPOWER_STATUS:  %#010x\n", readl(a->abox + ABOX_SYSPOWER_STATUS));
	seq_printf(s, "DYN_CLOCK_OFF:    %#010x\n", readl(a->abox + ABOX_DYN_CLOCK_OFF));
	seq_printf(s, "QCHANNEL_DISABLE: %#010x\n", readl(a->abox + ABOX_QCHANNEL_DISABLE));
	seq_printf(s, "ROUTE_CTRL0:      %#010x\n", readl(a->abox + ABOX_ROUTE_CTRL0));
	seq_printf(s, "SPUS_SBANK_RDMA0: %#010x\n", readl(a->abox + ABOX_SPUS_SBANK_RDMA0));
	seq_printf(s, "UAIF2_CTRL0:      %#010x\n", readl(a->abox + ABOX_UAIF2_CTRL0));
	seq_printf(s, "UAIF2_CTRL1:      %#010x\n", readl(a->abox + ABOX_UAIF2_CTRL1));
	seq_printf(s, "UAIF2_STATUS:     %#010x\n", readl(a->abox + ABOX_UAIF2_STATUS));
	seq_printf(s, "RDMA0_CTRL0:      %#010x\n", readl(a->abox + RDMA0_BASE + RDMA_CTRL0));
	seq_printf(s, "RDMA0_BUF_STR:    %#010x\n", readl(a->abox + RDMA0_BASE + RDMA_BUF_STR));
	seq_printf(s, "RDMA0_STATUS:     %#010x\n", readl(a->abox + RDMA0_BASE + RDMA_STATUS));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(abox_state);

static int abox_regs_show(struct seq_file *s, void *unused)
{
	struct exynos990_abox *a = s->private;
	static const u16 cmu_offs[] = {
		0x0100, 0x010c, 0x0140, 0x014c, 0x0600,
		0x1000, 0x1004, 0x1008, 0x100c, 0x1010, 0x1014, 0x1018, 0x101c, 0x1020,
		0x1800, 0x1804, 0x1808, 0x180c, 0x1824, 0x1828, 0x182c, 0x1830, 0x1834, 0x1838, 0x183c,
		0x2008, 0x2010, 0x2014, 0x2018, 0x201c, 0x2020, 0x2024, 0x2028, 0x202c, 0x2030,
	};
	unsigned int i, o;
	int ret;

	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	seq_puts(s, "=== ABOX 0x0000..0x007c ===\n");
	for (o = 0; o < 0x80; o += 4)
		seq_printf(s, "  +%#06x: %#010x\n", o, readl(a->abox + o));
	seq_puts(s, "=== ABOX SPUS 0x0200..0x0250 ===\n");
	for (o = 0x200; o < 0x250; o += 4)
		seq_printf(s, "  +%#06x: %#010x\n", o, readl(a->abox + o));
	seq_puts(s, "=== ABOX UAIF 0x0500..0x0540 ===\n");
	for (o = 0x500; o < 0x540; o += 4)
		seq_printf(s, "  +%#06x: %#010x\n", o, readl(a->abox + o));
	seq_puts(s, "=== ABOX RDMA0 0x1000..0x1040 ===\n");
	for (o = 0x1000; o < 0x1040; o += 4)
		seq_printf(s, "  +%#06x: %#010x\n", o, readl(a->abox + o));
	seq_puts(s, "=== CMU_AUD ===\n");
	for (i = 0; i < ARRAY_SIZE(cmu_offs); i++)
		seq_printf(s, "  +%#06x: %#010x\n", cmu_offs[i], readl(a->cmu + cmu_offs[i]));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(abox_regs);

static ssize_t abox_poke_write(struct file *file, const char __user *ubuf,
			       size_t count, loff_t *ppos)
{
	struct exynos990_abox *a = file_inode(file)->i_private;
	char buf[64], blk[8];
	unsigned int off, val;
	int n, ret;

	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	n = sscanf(buf, "%7s %x %x", blk, &off, &val);
	if (n != 3 || (off & 3))
		return -EINVAL;
	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	if (!strcmp(blk, "abox") && off < 0x4000)
		writel(val, a->abox + off);
	else if (!strcmp(blk, "cmu") && off < 0x3000)
		writel(val, a->cmu + off);
	else
		return -EINVAL;

	return count;
}

static const struct file_operations abox_poke_fops = {
	.write = abox_poke_write,
	.llseek = noop_llseek,
};

static int abox_dma_probe_show(struct seq_file *s, void *unused)
{
	struct exynos990_abox *a = s->private;
	void __iomem *r = a->abox + RDMA0_BASE;
	dma_addr_t dma;
	s16 *buf;
	u32 c0, c1, ctrl0, r0, r50, u50, val, mask;
	unsigned long audif_hz = clk_get_rate(a->audif);
	unsigned int div, i;
	int ret;

	ret = abox_ensure_hw_up(a);
	if (ret)
		return ret;

	buf = dma_alloc_coherent(a->dev, SZ_16K, &dma, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	for (i = 0; i < SZ_16K / 4; i++) {
		s16 v = (i % 48) < 24 ? 1024 : -1024;
		buf[2 * i] = v;
		buf[2 * i + 1] = v;
	}

	writel(readl(a->cmu + CMU_MUX_UAIF2) & ~0x3, a->cmu + CMU_MUX_UAIF2);
	writel(readl(a->cmu + CMU_GAT_UAIF2) | BIT(21), a->cmu + CMU_GAT_UAIF2);
	div = max(1UL, DIV_ROUND_CLOSEST_ULL(audif_hz, 48000 * 32));
	cmu_div_set(a->cmu + CMU_DIV_UAIF2, div - 1);

	c1 = (0x09 << 24) | (1 << 18) | (15 << 12) | BIT(22) | (15 << 6) | 15;
	writel(c1, a->abox + ABOX_UAIF2_CTRL1);
	c0 = (readl(a->abox + ABOX_UAIF2_CTRL0) & ~0x7) | UAIF_MODE_MASTER;
	writel(c0, a->abox + ABOX_UAIF2_CTRL0);

	writel(readl(r + RDMA_CTRL0) & ~RDMA_ENABLE, r + RDMA_CTRL0);
	readl_poll_timeout(r + RDMA_STATUS, val, !(val & RDMA_PROGRESS), 100, 20000);
	writel((readl(a->abox + ABOX_SPUS_SBANK_RDMA0) & ~GENMASK(29, 20)) | (512 << 16),
	       a->abox + ABOX_SPUS_SBANK_RDMA0);
	writel(min(vol_factor, 0x800000u), r + RDMA_VOL_FACTOR);
	writel((u32)dma, r + RDMA_BUF_STR);
	writel((u32)dma + SZ_16K, r + RDMA_BUF_END);
	writel((u32)dma, r + RDMA_STR_POINT);
	writel(SZ_4K, r + RDMA_BUF_OFFSET);
	ctrl0 = (8 << 19) | BIT(5) | (0x09 << 8);
	writel(ctrl0, r + RDMA_CTRL0);

	mask = 0xfU << route_shift;
	val = readl(a->abox + ABOX_ROUTE_CTRL0);
	writel((val & ~mask) | ((route_val & 0xfU) << route_shift),
	       a->abox + ABOX_ROUTE_CTRL0);

	writel(ctrl0 | RDMA_ENABLE, r + RDMA_CTRL0);
	r0 = readl(r + RDMA_STATUS);
	writel(c0 | UAIF_SPK_ENABLE, a->abox + ABOX_UAIF2_CTRL0);
	msleep(50);
	r50 = readl(r + RDMA_STATUS);
	u50 = readl(a->abox + ABOX_UAIF2_STATUS);

	writel(c0, a->abox + ABOX_UAIF2_CTRL0);
	usleep_range(500, 1000);
	writel(ctrl0, r + RDMA_CTRL0);

	seq_printf(s, "dma=%pad audif=%lu div=%u route0=%#010x sbank=%#010x\n",
		   &dma, audif_hz, div, readl(a->abox + ABOX_ROUTE_CTRL0),
		   readl(a->abox + ABOX_SPUS_SBANK_RDMA0));
	seq_printf(s, "UAIF2_C0=%#010x UAIF2_C1=%#010x UAIF2_ST=%#010x\n",
		   c0 | UAIF_SPK_ENABLE, c1, u50);
	seq_printf(s, "RDMA0_C0=%#010x st0=%#010x st50=%#010x\n",
		   ctrl0 | RDMA_ENABLE, r0, r50);

	dma_free_coherent(a->dev, SZ_16K, buf, dma);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(abox_dma_probe);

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

	a->abox = devm_platform_ioremap_resource_byname(pdev, "sfr");
	if (IS_ERR(a->abox))
		return PTR_ERR(a->abox);

	a->cmu = devm_ioremap(dev, 0x18c00000, 0x8000);
	if (!a->cmu)
		return -ENOMEM;

	for (i = 0; i < ARRAY_SIZE(abox_clk_names); i++)
		a->clks[i].id = abox_clk_names[i];
	ret = devm_clk_bulk_get(dev, ARRAY_SIZE(a->clks), a->clks);
	if (ret)
		return dev_err_probe(dev, ret, "clocks missing\n");
	a->audif = a->clks[1].clk;

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	ret = dma_declare_coherent_memory(dev, ABOX_DMA_RESV_PHYS,
					  ABOX_DMA_RESV_PHYS,
					  ABOX_DMA_RESV_SIZE);
	if (ret)
		dev_warn(dev, "dma_declare_coherent_memory failed (%d)\n", ret);
	else
		a->dma_resv_ok = true;

	pm_runtime_enable(dev);
	hrtimer_setup(&a->timer, abox_timer_fn, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	platform_set_drvdata(pdev, &a->card);

	ret = devm_snd_soc_register_component(dev, &abox_component,
					      &abox_uaif2_dai, 1);
	if (ret)
		goto err_pm;

	a->cpu.dai_name = abox_uaif2_dai.name;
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
		a->conf[i].dlc.of_node = a->codecs[i].of_node;
		a->conf[i].name_prefix = (i == 0) ? "Right" : "Left";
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
	a->card.codec_conf = a->conf;
	a->card.num_configs = 2;

	ret = devm_snd_soc_register_card(dev, &a->card);
err_codecs:
	for (i = 0; i < 2; i++)
		of_node_put(a->codecs[i].of_node);
	if (ret)
		goto err_pm;

	a->dbg = debugfs_create_dir("exynos990-abox", NULL);
	debugfs_create_file("state", 0444, a->dbg, a, &abox_state_fops);
	debugfs_create_file("regs", 0444, a->dbg, a, &abox_regs_fops);
	debugfs_create_file("poke", 0200, a->dbg, a, &abox_poke_fops);
	debugfs_create_file("dma_probe", 0444, a->dbg, a, &abox_dma_probe_fops);
	dev_info(dev, "c2s speaker card registered (boot-safe; dma=%s)\n",
		 a->dma_resv_ok ? "abox_reserved@0xf8000000" : "coherent");
	return 0;

err_pm:
	pm_runtime_disable(dev);
	return ret;
}

static void exynos990_abox_remove(struct platform_device *pdev)
{
	struct exynos990_abox *a = abox_from_dev(&pdev->dev);

	debugfs_remove_recursive(a->dbg);
	hrtimer_cancel(&a->timer);
	if (a->hw_active) {
		writel(readl(a->abox + RDMA0_BASE + RDMA_CTRL0) & ~RDMA_ENABLE,
		       a->abox + RDMA0_BASE + RDMA_CTRL0);
		writel(readl(a->abox + ABOX_UAIF2_CTRL0) & ~UAIF_SPK_ENABLE,
		       a->abox + ABOX_UAIF2_CTRL0);
		clk_bulk_disable_unprepare(ARRAY_SIZE(a->clks), a->clks);
		pm_runtime_put(&pdev->dev);
	}
	pm_runtime_disable(&pdev->dev);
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

MODULE_DESCRIPTION("Exynos 990 ABOX DSP-less UAIF2 CS35L41 playback driver");
MODULE_LICENSE("GPL");
