// SPDX-License-Identifier: GPL-2.0-only
/*
 * S2MPS19 RTC over Exynos ACPM firmware channel.
 */

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/interrupt.h>
#include <linux/mfd/samsung/rtc.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/rtc.h>

#define S2MPS19_TYPE_PMIC		0x01
#define S2MPS19_TYPE_RTC		0x02
#define S2MPS19_SPEEDY_CHAN		0

/* PMIC interrupt registers (S2MPS19_TYPE_PMIC) */
#define S2MPS19_PMIC_INT1		0x00
#define S2MPS19_PMIC_INT2		0x01
#define S2MPS19_PMIC_NUM_INT_REGS	7
#define S2MPS19_PMIC_INT2M		0x08
#define S2MPS19_PMIC_INT2_RTCA0		BIT(2)

/* RTC registers (S2MPS19_TYPE_RTC) */
#define S2MPS19_RTC_CTRL		0x00
#define S2MPS19_RTC_WTSR_SMPL		0x01
#define S2MPS19_RTC_UPDATE		0x02
#define S2MPS19_RTC_SEC			0x05
#define S2MPS19_RTC_ALARM0_SEC		0x0c
#define S2MPS19_RTC_TIME_REGS		7

#define S2MPS19_RTC_RUDR_MASK		BIT(0)
#define S2MPS19_RTC_WUDR_MASK		BIT(1)
#define S2MPS19_RTC_AUDR_MASK		BIT(4)

#define S2MPS19_UDR_MAX_RETRIES		20

enum {
	RTC_IDX_SEC = 0,
	RTC_IDX_MIN,
	RTC_IDX_HOUR,
	RTC_IDX_WDAY,
	RTC_IDX_MDAY,
	RTC_IDX_MON,
	RTC_IDX_YEAR,
};

struct s2mps19_rtc_acpm {
	struct device *dev;
	struct acpm_handle *acpm;
	struct rtc_device *rtc_dev;
	struct mutex lock;
	unsigned int chan_id;
	int irq;
};

static int s2mps19_rtc_read(struct s2mps19_rtc_acpm *info, u8 reg, u8 *val)
{
	return info->acpm->ops->pmic.read_reg(info->acpm, info->chan_id,
					       S2MPS19_TYPE_RTC, reg,
					       S2MPS19_SPEEDY_CHAN, val);
}

static int s2mps19_rtc_update(struct s2mps19_rtc_acpm *info, u8 reg, u8 val,
			      u8 mask)
{
	return info->acpm->ops->pmic.update_reg(info->acpm, info->chan_id,
						 S2MPS19_TYPE_RTC, reg,
						 S2MPS19_SPEEDY_CHAN, val,
						 mask);
}

static int s2mps19_rtc_bulk_read(struct s2mps19_rtc_acpm *info, u8 reg,
				 u8 count, u8 *buf)
{
	return info->acpm->ops->pmic.bulk_read(info->acpm, info->chan_id,
						S2MPS19_TYPE_RTC, reg,
						S2MPS19_SPEEDY_CHAN, count,
						buf);
}

static int s2mps19_rtc_bulk_write(struct s2mps19_rtc_acpm *info, u8 reg,
				  u8 count, const u8 *buf)
{
	return info->acpm->ops->pmic.bulk_write(info->acpm, info->chan_id,
						 S2MPS19_TYPE_RTC, reg,
						 S2MPS19_SPEEDY_CHAN, count,
						 buf);
}

static int s2mps19_rtc_pulse_udr(struct s2mps19_rtc_acpm *info, u8 mask,
				 bool warn_only)
{
	int i, ret;
	u8 val = 0;

	ret = s2mps19_rtc_update(info, S2MPS19_RTC_UPDATE, mask, mask);
	if (ret)
		return ret;

	for (i = 0; i < S2MPS19_UDR_MAX_RETRIES; i++) {
		ret = s2mps19_rtc_read(info, S2MPS19_RTC_UPDATE, &val);
		if (ret)
			return ret;
		if (!(val & mask))
			return 0;
		usleep_range(500, 1000);
	}

	if (warn_only) {
		dev_warn_once(info->dev,
			      "RTC_UPDATE mask 0x%02x did not clear (val=0x%02x)\n",
			      mask, val);
		return 0;
	}

	dev_err(info->dev, "timeout waiting for RTC_UPDATE mask 0x%02x (val=0x%02x)\n",
		mask, val);
	return -ETIMEDOUT;
}

static void s2mps19_rtc_data_to_tm(const u8 *data, struct rtc_time *tm)
{
	u8 wday = data[RTC_IDX_WDAY] & 0x7f;

	tm->tm_sec = data[RTC_IDX_SEC] & 0x7f;
	tm->tm_min = data[RTC_IDX_MIN] & 0x7f;
	tm->tm_hour = data[RTC_IDX_HOUR] & 0x1f;
	tm->tm_wday = wday ? ffs(wday) - 1 : 0;
	tm->tm_mday = data[RTC_IDX_MDAY] & 0x1f;
	tm->tm_mon = (data[RTC_IDX_MON] & 0x0f) - 1;
	tm->tm_year = (data[RTC_IDX_YEAR] & 0x7f) + 100;
	tm->tm_yday = 0;
	tm->tm_isdst = 0;
}

static void s2mps19_rtc_tm_to_data(const struct rtc_time *tm, u8 *data)
{
	data[RTC_IDX_SEC] = tm->tm_sec;
	data[RTC_IDX_MIN] = tm->tm_min;
	data[RTC_IDX_HOUR] = tm->tm_hour >= 12 ?
			     (tm->tm_hour | HOUR_PM_MASK) :
			     (tm->tm_hour & ~HOUR_PM_MASK);
	data[RTC_IDX_WDAY] = BIT(tm->tm_wday & 7);
	data[RTC_IDX_MDAY] = tm->tm_mday;
	data[RTC_IDX_MON] = tm->tm_mon + 1;
	data[RTC_IDX_YEAR] = tm->tm_year - 100;
}

static int s2mps19_rtc_mask_alarm_irq(struct s2mps19_rtc_acpm *info, bool mask)
{
	u8 int_regs[S2MPS19_PMIC_NUM_INT_REGS];
	int ret;

	if (!mask) {
		ret = info->acpm->ops->pmic.bulk_read(info->acpm, info->chan_id,
						      S2MPS19_TYPE_PMIC,
						      S2MPS19_PMIC_INT1,
						      S2MPS19_SPEEDY_CHAN,
						      S2MPS19_PMIC_NUM_INT_REGS,
						      int_regs);
		if (ret)
			return ret;
	}

	return info->acpm->ops->pmic.update_reg(info->acpm, info->chan_id,
						S2MPS19_TYPE_PMIC,
						S2MPS19_PMIC_INT2M,
						S2MPS19_SPEEDY_CHAN,
						mask ? S2MPS19_PMIC_INT2_RTCA0 : 0,
						S2MPS19_PMIC_INT2_RTCA0);
}

static int s2mps19_rtc_read_time(struct device *dev, struct rtc_time *tm)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);
	u8 data[S2MPS19_RTC_TIME_REGS];
	int ret;

	mutex_lock(&info->lock);
	ret = s2mps19_rtc_pulse_udr(info, S2MPS19_RTC_RUDR_MASK, true);
	if (!ret)
		ret = s2mps19_rtc_bulk_read(info, S2MPS19_RTC_SEC,
					    S2MPS19_RTC_TIME_REGS, data);
	mutex_unlock(&info->lock);
	if (ret)
		return ret;

	s2mps19_rtc_data_to_tm(data, tm);
	return 0;
}

static int s2mps19_rtc_set_time(struct device *dev, struct rtc_time *tm)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);
	u8 data[S2MPS19_RTC_TIME_REGS];
	int ret;

	s2mps19_rtc_tm_to_data(tm, data);

	mutex_lock(&info->lock);
	ret = s2mps19_rtc_bulk_write(info, S2MPS19_RTC_SEC,
				     S2MPS19_RTC_TIME_REGS, data);
	if (!ret)
		ret = s2mps19_rtc_pulse_udr(info, S2MPS19_RTC_WUDR_MASK, false);
	mutex_unlock(&info->lock);

	return ret;
}

static int s2mps19_rtc_read_alarm(struct device *dev, struct rtc_wkalrm *alrm)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);
	u8 data[S2MPS19_RTC_TIME_REGS];
	int i, ret;

	mutex_lock(&info->lock);
	ret = s2mps19_rtc_bulk_read(info, S2MPS19_RTC_ALARM0_SEC,
				    S2MPS19_RTC_TIME_REGS, data);
	mutex_unlock(&info->lock);
	if (ret)
		return ret;

	s2mps19_rtc_data_to_tm(data, &alrm->time);
	alrm->enabled = 0;
	for (i = 0; i < S2MPS19_RTC_TIME_REGS; i++) {
		if (data[i] & ALARM_ENABLE_MASK) {
			alrm->enabled = 1;
			break;
		}
	}
	alrm->pending = 0;

	return 0;
}

static int s2mps19_rtc_set_alarm_enable_locked(struct s2mps19_rtc_acpm *info,
					       bool enable)
{
	u8 data[S2MPS19_RTC_TIME_REGS];
	int i, ret;

	ret = s2mps19_rtc_bulk_read(info, S2MPS19_RTC_ALARM0_SEC,
				    S2MPS19_RTC_TIME_REGS, data);
	if (ret)
		return ret;

	if (enable) {
		data[RTC_IDX_SEC] |= ALARM_ENABLE_MASK;
		data[RTC_IDX_MIN] |= ALARM_ENABLE_MASK;
		data[RTC_IDX_HOUR] |= ALARM_ENABLE_MASK;
		data[RTC_IDX_WDAY] &= ~ALARM_ENABLE_MASK;
		if (data[RTC_IDX_MDAY] & 0x1f)
			data[RTC_IDX_MDAY] |= ALARM_ENABLE_MASK;
		if (data[RTC_IDX_MON] & 0x0f)
			data[RTC_IDX_MON] |= ALARM_ENABLE_MASK;
		if (data[RTC_IDX_YEAR] & 0x7f)
			data[RTC_IDX_YEAR] |= ALARM_ENABLE_MASK;
	} else {
		for (i = 0; i < S2MPS19_RTC_TIME_REGS; i++)
			data[i] &= ~ALARM_ENABLE_MASK;
	}

	ret = s2mps19_rtc_bulk_write(info, S2MPS19_RTC_ALARM0_SEC,
				     S2MPS19_RTC_TIME_REGS, data);
	if (ret)
		return ret;

	ret = s2mps19_rtc_pulse_udr(info, S2MPS19_RTC_AUDR_MASK, false);
	if (ret)
		return ret;

	if (info->irq > 0)
		ret = s2mps19_rtc_mask_alarm_irq(info, !enable);

	return ret;
}

static int s2mps19_rtc_set_alarm(struct device *dev, struct rtc_wkalrm *alrm)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);
	u8 data[S2MPS19_RTC_TIME_REGS];
	int ret;

	s2mps19_rtc_tm_to_data(&alrm->time, data);

	mutex_lock(&info->lock);
	ret = s2mps19_rtc_set_alarm_enable_locked(info, false);
	if (ret)
		goto out;

	ret = s2mps19_rtc_bulk_write(info, S2MPS19_RTC_ALARM0_SEC,
				     S2MPS19_RTC_TIME_REGS, data);
	if (ret)
		goto out;

	ret = s2mps19_rtc_pulse_udr(info, S2MPS19_RTC_AUDR_MASK, false);
	if (ret)
		goto out;

	if (alrm->enabled)
		ret = s2mps19_rtc_set_alarm_enable_locked(info, true);
out:
	mutex_unlock(&info->lock);
	return ret;
}

static int s2mps19_rtc_alarm_irq_enable(struct device *dev,
					unsigned int enabled)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);
	int ret;

	mutex_lock(&info->lock);
	ret = s2mps19_rtc_set_alarm_enable_locked(info, !!enabled);
	mutex_unlock(&info->lock);

	return ret;
}

static irqreturn_t s2mps19_rtc_alarm_irq(int irq, void *data)
{
	struct s2mps19_rtc_acpm *info = data;
	u8 int_regs[S2MPS19_PMIC_NUM_INT_REGS];
	bool any = false;
	int i, ret;

	ret = info->acpm->ops->pmic.bulk_read(info->acpm, info->chan_id,
					      S2MPS19_TYPE_PMIC,
					      S2MPS19_PMIC_INT1,
					      S2MPS19_SPEEDY_CHAN,
					      S2MPS19_PMIC_NUM_INT_REGS,
					      int_regs);
	if (ret) {
		dev_err_ratelimited(info->dev, "failed to read PMIC INT regs: %d\n",
				    ret);
		return IRQ_NONE;
	}

	if (int_regs[1] & S2MPS19_PMIC_INT2_RTCA0)
		rtc_update_irq(info->rtc_dev, 1, RTC_IRQF | RTC_AF);

	for (i = 0; i < S2MPS19_PMIC_NUM_INT_REGS; i++) {
		if (int_regs[i])
			any = true;
	}

	return any ? IRQ_HANDLED : IRQ_NONE;
}

static const struct rtc_class_ops s2mps19_rtc_ops = {
	.read_time		= s2mps19_rtc_read_time,
	.set_time		= s2mps19_rtc_set_time,
	.read_alarm		= s2mps19_rtc_read_alarm,
	.set_alarm		= s2mps19_rtc_set_alarm,
	.alarm_irq_enable	= s2mps19_rtc_alarm_irq_enable,
};

static int s2mps19_rtc_init_reg(struct s2mps19_rtc_acpm *info)
{
	u8 ctrl = 0;
	int ret;

	ret = s2mps19_rtc_read(info, S2MPS19_RTC_CTRL, &ctrl);
	if (ret)
		return ret;

	if ((ctrl & (BCD_EN_MASK | MODEL24_MASK)) != MODEL24_MASK) {
		ret = s2mps19_rtc_update(info, S2MPS19_RTC_CTRL, MODEL24_MASK,
					 BCD_EN_MASK | MODEL24_MASK);
		if (ret)
			return ret;

		ret = s2mps19_rtc_pulse_udr(info, S2MPS19_RTC_AUDR_MASK, false);
		if (ret)
			return ret;
	}

	if (info->irq > 0)
		return s2mps19_rtc_mask_alarm_irq(info, true);

	return 0;
}

static int s2mps19_rtc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *acpm_np;
	struct s2mps19_rtc_acpm *info;
	u32 chan_id;
	int irq, ret;

	info = devm_kzalloc(dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	acpm_np = of_get_parent(dev->of_node);
	if (!acpm_np)
		return -ENODEV;

	info->acpm = devm_acpm_get_by_node(dev, acpm_np);
	of_node_put(acpm_np);
	if (IS_ERR(info->acpm))
		return dev_err_probe(dev, PTR_ERR(info->acpm),
				     "failed to get ACPM handle\n");

	if (of_property_read_u32(dev->of_node, "acpm-ipc-channel", &chan_id))
		return dev_err_probe(dev, -EINVAL, "missing acpm-ipc-channel\n");

	info->dev = dev;
	info->chan_id = chan_id;
	mutex_init(&info->lock);

	irq = platform_get_irq_optional(pdev, 0);
	if (irq > 0)
		info->irq = irq;
	else if (irq == -ENXIO || irq == -ENOENT)
		info->irq = 0;
	else
		return dev_err_probe(dev, irq ? : -EINVAL, "failed to get IRQ\n");

	platform_set_drvdata(pdev, info);

	ret = s2mps19_rtc_init_reg(info);
	if (ret)
		return dev_err_probe(dev, ret, "failed to initialize RTC\n");

	info->rtc_dev = devm_rtc_allocate_device(dev);
	if (IS_ERR(info->rtc_dev))
		return PTR_ERR(info->rtc_dev);

	info->rtc_dev->ops = &s2mps19_rtc_ops;
	info->rtc_dev->range_min = RTC_TIMESTAMP_BEGIN_2000;
	info->rtc_dev->range_max = RTC_TIMESTAMP_END_2099;

	if (info->irq > 0) {
		ret = devm_request_threaded_irq(dev, info->irq, NULL,
						s2mps19_rtc_alarm_irq,
						IRQF_ONESHOT, "s2mps19-rtc",
						info);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to request IRQ %d\n",
					     info->irq);

		ret = devm_device_init_wakeup(dev);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to init wakeup\n");
	} else {
		clear_bit(RTC_FEATURE_ALARM, info->rtc_dev->features);
	}

	ret = devm_rtc_register_device(info->rtc_dev);
	if (ret)
		return ret;

	dev_info(dev, "S2MPS19 RTC over ACPM channel %u (irq=%d)\n",
		 info->chan_id, info->irq);

	return 0;
}

static int s2mps19_rtc_suspend(struct device *dev)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);

	if (info->irq > 0 && device_may_wakeup(dev))
		return enable_irq_wake(info->irq);

	return 0;
}

static int s2mps19_rtc_resume(struct device *dev)
{
	struct s2mps19_rtc_acpm *info = dev_get_drvdata(dev);

	if (info->irq > 0 && device_may_wakeup(dev))
		return disable_irq_wake(info->irq);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(s2mps19_rtc_pm_ops, s2mps19_rtc_suspend,
			      s2mps19_rtc_resume);

static const struct of_device_id s2mps19_rtc_acpm_match[] = {
	{ .compatible = "samsung,s2mps19-acpm-rtc" },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mps19_rtc_acpm_match);

static struct platform_driver s2mps19_rtc_acpm_driver = {
	.driver = {
		.name		= "s2mps19-acpm-rtc",
		.of_match_table	= s2mps19_rtc_acpm_match,
		.pm		= pm_sleep_ptr(&s2mps19_rtc_pm_ops),
	},
	.probe = s2mps19_rtc_probe,
};
module_platform_driver(s2mps19_rtc_acpm_driver);

MODULE_DESCRIPTION("Samsung S2MPS19 RTC over Exynos ACPM");
MODULE_LICENSE("GPL");
