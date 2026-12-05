// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal I2C bring-up & force-feedback scaffold for Cirrus Logic CS40L25A
 * LRA haptic driver (Samsung Galaxy Note20 Ultra c2s, issue #46).
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define CS40L25A_DEVID		0x00000000
#define CS40L25A_REVID		0x00000004
#define CS40L25A_BASIC_SM	0x0280015c
#define CS40L25A_BASIC_FREQ	0x0280017c
#define CS40L25A_BASIC_LEVEL	0x02800180
#define CS40L25A_BASIC_DUR	0x02800184
#define CS40L25A_BASIC_TRIG	0x02800188
#define CS40L25A_BASIC_AMP_ST	0x0280018c
#define CS40L25A_LASTREG	0x03ffffff

#define CS40L25A_LRA_FREQ_HZ	160
#define CS40L25A_MAX_LEVEL	0xc8
#define CS40L25A_PULSE_UNITS	15 /* 15 * 4 ms = 60 ms */

struct cs40l25a_priv {
	struct device *dev;
	struct regmap *regmap;
	struct gpio_desc *reset_gpio;
	struct input_dev *input;
	struct work_struct play_work;
	u16 magnitude;
};

static const struct regmap_config cs40l25a_regmap_config = {
	.reg_bits = 32,
	.val_bits = 32,
	.reg_stride = 4,
	.reg_format_endian = REGMAP_ENDIAN_BIG,
	.val_format_endian = REGMAP_ENDIAN_BIG,
	.max_register = CS40L25A_LASTREG,
	.cache_type = REGCACHE_NONE,
};

static void cs40l25a_play_work(struct work_struct *work)
{
	struct cs40l25a_priv *priv = container_of(work, struct cs40l25a_priv,
						  play_work);
	u16 mag = READ_ONCE(priv->magnitude);
	u32 level;

	if (!mag)
		return;

	level = max_t(u32, 1, ((u32)mag * CS40L25A_MAX_LEVEL) / 0xffffU);
	regmap_write(priv->regmap, CS40L25A_BASIC_FREQ, CS40L25A_LRA_FREQ_HZ);
	regmap_write(priv->regmap, CS40L25A_BASIC_LEVEL, level);
	regmap_write(priv->regmap, CS40L25A_BASIC_DUR, CS40L25A_PULSE_UNITS);
	regmap_write(priv->regmap, CS40L25A_BASIC_TRIG, 1);
}

static int cs40l25a_play(struct input_dev *input, void *data,
			 struct ff_effect *effect)
{
	struct cs40l25a_priv *priv = input_get_drvdata(input);

	WRITE_ONCE(priv->magnitude,
		   max(effect->u.rumble.strong_magnitude,
		       effect->u.rumble.weak_magnitude));
	schedule_work(&priv->play_work);

	return 0;
}

static void cs40l25a_close(struct input_dev *input)
{
	struct cs40l25a_priv *priv = input_get_drvdata(input);

	cancel_work_sync(&priv->play_work);
	WRITE_ONCE(priv->magnitude, 0);
}

static int cs40l25a_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct cs40l25a_priv *priv;
	u32 devid = 0, revid = 0;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	INIT_WORK(&priv->play_work, cs40l25a_play_work);
	i2c_set_clientdata(client, priv);

	priv->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(priv->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(priv->reset_gpio),
				     "Failed to get reset GPIO\n");

	if (priv->reset_gpio) {
		usleep_range(2000, 2200);
		gpiod_set_value_cansleep(priv->reset_gpio, 1);
		usleep_range(3100, 3500);
	}

	priv->regmap = devm_regmap_init_i2c(client, &cs40l25a_regmap_config);
	if (IS_ERR(priv->regmap))
		return dev_err_probe(dev, PTR_ERR(priv->regmap),
				     "Failed to initialize regmap\n");

	ret = regmap_read(priv->regmap, CS40L25A_DEVID, &devid);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read DEVID\n");

	ret = regmap_read(priv->regmap, CS40L25A_REVID, &revid);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read REVID\n");

	if (!devid || devid == 0xffffffffU)
		return dev_err_probe(dev, -ENODEV,
				     "Invalid CS40L25A DEVID 0x%08x\n", devid);

	dev_info(dev, "cs40l25a: devid=0x%08x revid=0x%08x\n", devid, revid);

	priv->input = devm_input_allocate_device(dev);
	if (!priv->input)
		return -ENOMEM;

	priv->input->name = "cs40l25a-haptics";
	priv->input->id.bustype = BUS_I2C;
	priv->input->id.product = devid & 0xffff;
	priv->input->id.version = revid & 0xffff;
	priv->input->close = cs40l25a_close;

	input_set_drvdata(priv->input, priv);
	input_set_capability(priv->input, EV_FF, FF_RUMBLE);

	ret = input_ff_create_memless(priv->input, NULL, cs40l25a_play);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to create memless FF\n");

	ret = input_register_device(priv->input);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to register input device\n");

	return 0;
}

static void cs40l25a_remove(struct i2c_client *client)
{
	struct cs40l25a_priv *priv = i2c_get_clientdata(client);

	cancel_work_sync(&priv->play_work);
	if (priv->reset_gpio)
		gpiod_set_value_cansleep(priv->reset_gpio, 0);
}

static const struct i2c_device_id cs40l25a_id[] = {
	{ "cs40l25a" },
	{ "cs40l25" },
	{}
};
MODULE_DEVICE_TABLE(i2c, cs40l25a_id);

static const struct of_device_id cs40l25a_of_match[] = {
	{ .compatible = "cirrus,cs40l25a" },
	{ .compatible = "cirrus,cs40l25" },
	{}
};
MODULE_DEVICE_TABLE(of, cs40l25a_of_match);

static struct i2c_driver cs40l25a_driver = {
	.driver = {
		.name = "cs40l25a",
		.of_match_table = cs40l25a_of_match,
	},
	.id_table = cs40l25a_id,
	.probe = cs40l25a_probe,
	.remove = cs40l25a_remove,
};
module_i2c_driver(cs40l25a_driver);

MODULE_DESCRIPTION("Cirrus Logic CS40L25A I2C Haptics Driver");
MODULE_LICENSE("GPL");
