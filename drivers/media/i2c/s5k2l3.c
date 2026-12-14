// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal V4L2/CCI probe driver for Samsung S5K2L3 rear ultra-wide sensor
 * (Galaxy Note20 Ultra c2s, issue #41).
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#define S5K2L3_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define S5K2L3_MCLK_FREQ_26MHZ		(26 * HZ_PER_MHZ)

#define S5K2L3_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K2L3_REG_REVISION		CCI_REG16(0x0002)

#define S5K2L3_ACTIVE_WIDTH		4000
#define S5K2L3_ACTIVE_HEIGHT		3000

static const char * const s5k2l3_supply_names[] = {
	"vdda",
	"vddd",
	"vddio",
	"vddp",
};

#define S5K2L3_NUM_SUPPLIES	ARRAY_SIZE(s5k2l3_supply_names)

struct s5k2l3 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_default;
	struct pinctrl_state *pins_active;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K2L3_NUM_SUPPLIES];
	struct v4l2_subdev sd;
	struct media_pad pad;
};

static inline struct s5k2l3 *to_s5k2l3(struct v4l2_subdev *sd)
{
	return container_of(sd, struct s5k2l3, sd);
}

static int s5k2l3_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2l3 *s5k2l3 = to_s5k2l3(sd);
	int ret;

	ret = regulator_bulk_enable(S5K2L3_NUM_SUPPLIES, s5k2l3->supplies);
	if (ret)
		return ret;

	usleep_range(3000, 4000);

	gpiod_set_value_cansleep(s5k2l3->reset_gpio, 1);
	usleep_range(1000, 1500);

	if (s5k2l3->pinctrl && !IS_ERR(s5k2l3->pins_active)) {
		ret = pinctrl_select_state(s5k2l3->pinctrl, s5k2l3->pins_active);
		if (ret)
			goto disable_regulators;
	}

	ret = clk_prepare_enable(s5k2l3->mclk);
	if (ret)
		goto restore_pinctrl;

	usleep_range(2500, 3000);

	gpiod_set_value_cansleep(s5k2l3->reset_gpio, 0);
	usleep_range(10 * USEC_PER_MSEC, 15 * USEC_PER_MSEC);

	return 0;

restore_pinctrl:
	if (s5k2l3->pinctrl && !IS_ERR(s5k2l3->pins_default))
		pinctrl_select_state(s5k2l3->pinctrl, s5k2l3->pins_default);

disable_regulators:
	regulator_bulk_disable(S5K2L3_NUM_SUPPLIES, s5k2l3->supplies);
	return ret;
}

static int s5k2l3_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2l3 *s5k2l3 = to_s5k2l3(sd);

	gpiod_set_value_cansleep(s5k2l3->reset_gpio, 1);
	clk_disable_unprepare(s5k2l3->mclk);

	if (s5k2l3->pinctrl && !IS_ERR(s5k2l3->pins_default))
		pinctrl_select_state(s5k2l3->pinctrl, s5k2l3->pins_default);

	regulator_bulk_disable(S5K2L3_NUM_SUPPLIES, s5k2l3->supplies);
	return 0;
}

static int s5k2l3_identify_sensor(struct s5k2l3 *s5k2l3)
{
	u64 chip_id = 0;
	u64 rev_id = 0;
	int ret;

	ret = cci_read(s5k2l3->regmap, S5K2L3_REG_CHIP_ID, &chip_id, NULL);
	if (ret) {
		dev_err(s5k2l3->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	ret = cci_read(s5k2l3->regmap, S5K2L3_REG_REVISION, &rev_id, NULL);
	if (ret) {
		dev_err(s5k2l3->dev, "failed to read revision: %d\n", ret);
		return ret;
	}

	if (chip_id == 0 || chip_id == 0xffff) {
		dev_err(s5k2l3->dev, "invalid S5K2L3 chip_id=0x%04llx rev=0x%04llx\n",
			chip_id, rev_id);
		return -ENODEV;
	}

	dev_info(s5k2l3->dev, "identified S5K2L3 chip_id=0x%04llx rev=0x%04llx\n",
		 chip_id, rev_id);
	return 0;
}

static int s5k2l3_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct v4l2_mbus_framefmt *fmt =
		v4l2_subdev_state_get_format(state, 0);

	fmt->width = S5K2L3_ACTIVE_WIDTH;
	fmt->height = S5K2L3_ACTIVE_HEIGHT;
	fmt->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	fmt->field = V4L2_FIELD_NONE;
	return 0;
}

static const struct v4l2_subdev_pad_ops s5k2l3_pad_ops = {
	.get_fmt = v4l2_subdev_get_fmt,
};

static const struct v4l2_subdev_ops s5k2l3_subdev_ops = {
	.pad = &s5k2l3_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k2l3_internal_ops = {
	.init_state = s5k2l3_init_state,
};

static int s5k2l3_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5k2l3 *s5k2l3;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k2l3 = devm_kzalloc(dev, sizeof(*s5k2l3), GFP_KERNEL);
	if (!s5k2l3)
		return -ENOMEM;

	s5k2l3->dev = dev;
	v4l2_i2c_subdev_init(&s5k2l3->sd, client, &s5k2l3_subdev_ops);

	s5k2l3->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k2l3->regmap))
		return dev_err_probe(dev, PTR_ERR(s5k2l3->regmap),
				     "failed to init CCI\n");

	s5k2l3->mclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(s5k2l3->mclk))
		return dev_err_probe(dev, PTR_ERR(s5k2l3->mclk),
				     "failed to get MCLK clock\n");

	freq = clk_get_rate(s5k2l3->mclk);
	if (freq != S5K2L3_MCLK_FREQ_24MHZ && freq != S5K2L3_MCLK_FREQ_26MHZ)
		return dev_err_probe(dev, -EINVAL,
				     "unsupported MCLK rate %lu\n", freq);

	s5k2l3->reset_gpio = devm_gpiod_get_optional(dev, "reset",
						     GPIOD_OUT_HIGH);
	if (IS_ERR(s5k2l3->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(s5k2l3->reset_gpio),
				     "failed to get reset GPIO\n");

	s5k2l3->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(s5k2l3->pinctrl)) {
		ret = PTR_ERR(s5k2l3->pinctrl);
		if (ret != -ENODEV)
			return dev_err_probe(dev, ret,
					     "failed to get pinctrl\n");
		s5k2l3->pinctrl = NULL;
	} else {
		s5k2l3->pins_default = pinctrl_lookup_state(s5k2l3->pinctrl,
							    "default");
		s5k2l3->pins_active = pinctrl_lookup_state(s5k2l3->pinctrl,
							   "active");
	}

	for (i = 0; i < S5K2L3_NUM_SUPPLIES; i++)
		s5k2l3->supplies[i].supply = s5k2l3_supply_names[i];

	ret = devm_regulator_bulk_get(dev, S5K2L3_NUM_SUPPLIES,
				      s5k2l3->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	ret = s5k2l3_power_on(dev);
	if (ret)
		return ret;

	ret = s5k2l3_identify_sensor(s5k2l3);
	if (ret)
		goto power_off;

	s5k2l3->sd.internal_ops = &s5k2l3_internal_ops;
	s5k2l3->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k2l3->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k2l3->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k2l3->sd.entity, 1, &s5k2l3->pad);
	if (ret)
		goto power_off;

	ret = v4l2_subdev_init_finalize(&s5k2l3->sd);
	if (ret < 0)
		goto media_cleanup;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev_sensor(&s5k2l3->sd);
	if (ret < 0)
		goto subdev_cleanup;

	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&s5k2l3->sd);
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);

media_cleanup:
	media_entity_cleanup(&s5k2l3->sd.entity);

power_off:
	s5k2l3_power_off(dev);
	return ret;
}

static void s5k2l3_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k2l3 *s5k2l3 = to_s5k2l3(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	pm_runtime_disable(s5k2l3->dev);

	if (!pm_runtime_status_suspended(s5k2l3->dev)) {
		s5k2l3_power_off(s5k2l3->dev);
		pm_runtime_set_suspended(s5k2l3->dev);
	}
}

static const struct dev_pm_ops s5k2l3_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(s5k2l3_power_off, s5k2l3_power_on, NULL)
};

static const struct of_device_id s5k2l3_of_match[] = {
	{ .compatible = "samsung,s5k2l3" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k2l3_of_match);

static struct i2c_driver s5k2l3_i2c_driver = {
	.driver = {
		.name = "s5k2l3",
		.pm = &s5k2l3_pm_ops,
		.of_match_table = s5k2l3_of_match,
	},
	.probe = s5k2l3_probe,
	.remove = s5k2l3_remove,
};
module_i2c_driver(s5k2l3_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K2L3 rear ultra-wide camera sensor probe driver");
MODULE_LICENSE("GPL");
