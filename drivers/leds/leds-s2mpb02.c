// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal I2C probe & torch/flash LED scaffold for Samsung S2MPB02 sub-PMIC
 * (Galaxy Note20 Ultra c2s, issue #46).
 */

#include <linux/fwnode.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>

#define S2MPB02_REG_ID		0x00
#define S2MPB02_REG_FLED_CTRL1	0x12
#define S2MPB02_REG_FLED_CUR1	0x14
#define S2MPB02_REG_FLED_TIME1	0x15
#define S2MPB02_REG_L1CTRL	0x1e

#define S2MPB02_LDO_MIN_UV	600000
#define S2MPB02_LDO_STEP1_UV	12500
#define S2MPB02_LDO_STEP2_UV	25000
#define S2MPB02_LDO_N_VOLTAGES	128
#define S2MPB02_LDO_VSEL_MASK	0x7f
#define S2MPB02_LDO_ENABLE_MASK	0x80
#define S2MPB02_NUM_LDOS	18

#define S2MPB02_FLED_EN_MODE_MASK	0xc0
#define S2MPB02_FLED_TORCH_ON		0xc0
#define S2MPB02_FLED_OFF		0x00
#define S2MPB02_FLED_LV_EN_MASK		0x08
#define S2MPB02_TORCH_CUR_MASK		0x0f
#define S2MPB02_TORCH_TIME_MASK		0x0f

struct s2mpb02_led_priv {
	struct device *dev;
	struct regmap *regmap;
	struct gpio_desc *torch_gpio;
	struct led_classdev torch_cdev;
};

static const struct regmap_config s2mpb02_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
	.cache_type = REGCACHE_NONE,
};

static int s2mpb02_torch_set(struct led_classdev *cdev,
			      enum led_brightness brightness)
{
	struct s2mpb02_led_priv *priv = container_of(cdev,
						     struct s2mpb02_led_priv,
						     torch_cdev);
	int ret;

	if (!brightness) {
		ret = regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_CTRL1,
					 S2MPB02_FLED_EN_MODE_MASK,
					 S2MPB02_FLED_OFF);
		if (ret)
			return ret;
		return regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_CUR1,
					  S2MPB02_TORCH_CUR_MASK, 0);
	}

	ret = regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_CUR1,
				 S2MPB02_TORCH_CUR_MASK,
				 min_t(unsigned int, brightness,
				       S2MPB02_TORCH_CUR_MASK));
	if (ret)
		return ret;

	return regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_CTRL1,
				  S2MPB02_FLED_EN_MODE_MASK,
				  S2MPB02_FLED_TORCH_ON);
}

static const struct regulator_ops s2mpb02_ldo_ops = {
	.list_voltage		= regulator_list_voltage_linear,
	.map_voltage		= regulator_map_voltage_linear,
	.is_enabled		= regulator_is_enabled_regmap,
	.enable			= regulator_enable_regmap,
	.disable		= regulator_disable_regmap,
	.get_voltage_sel	= regulator_get_voltage_sel_regmap,
	.set_voltage_sel	= regulator_set_voltage_sel_regmap,
};

#define S2MPB02_LDO_DESC(num, step) {					\
	.name		= "s2mpb02-ldo" #num,				\
	.of_match	= "s2mpb02-ldo" #num,				\
	.regulators_node = "regulators",				\
	.id		= (num) - 1,					\
	.ops		= &s2mpb02_ldo_ops,				\
	.type		= REGULATOR_VOLTAGE,				\
	.owner		= THIS_MODULE,					\
	.min_uV		= S2MPB02_LDO_MIN_UV,				\
	.uV_step	= (step),					\
	.n_voltages	= S2MPB02_LDO_N_VOLTAGES,			\
	.vsel_reg	= S2MPB02_REG_L1CTRL + (num) - 1,		\
	.vsel_mask	= S2MPB02_LDO_VSEL_MASK,			\
	.enable_reg	= S2MPB02_REG_L1CTRL + (num) - 1,		\
	.enable_mask	= S2MPB02_LDO_ENABLE_MASK,			\
	.enable_val	= S2MPB02_LDO_ENABLE_MASK,			\
}

static const struct regulator_desc s2mpb02_regulators[S2MPB02_NUM_LDOS] = {
	S2MPB02_LDO_DESC(1, S2MPB02_LDO_STEP1_UV),
	S2MPB02_LDO_DESC(2, S2MPB02_LDO_STEP1_UV),
	S2MPB02_LDO_DESC(3, S2MPB02_LDO_STEP1_UV),
	S2MPB02_LDO_DESC(4, S2MPB02_LDO_STEP1_UV),
	S2MPB02_LDO_DESC(5, S2MPB02_LDO_STEP1_UV),
	S2MPB02_LDO_DESC(6, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(7, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(8, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(9, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(10, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(11, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(12, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(13, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(14, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(15, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(16, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(17, S2MPB02_LDO_STEP2_UV),
	S2MPB02_LDO_DESC(18, S2MPB02_LDO_STEP2_UV),
};

static int s2mpb02_register_regulators(struct s2mpb02_led_priv *priv)
{
	struct device *dev = priv->dev;
	struct device_node *regs_np;
	int i, count = 0;

	regs_np = of_get_child_by_name(dev->of_node, "regulators");
	if (!regs_np)
		return 0;

	for (i = 0; i < ARRAY_SIZE(s2mpb02_regulators); i++) {
		struct device_node *child;
		struct regulator_config cfg = {
			.dev = dev,
			.regmap = priv->regmap,
		};
		struct regulator_dev *rdev;

		child = of_get_child_by_name(regs_np,
					     s2mpb02_regulators[i].of_match);
		if (!child)
			continue;
		of_node_put(child);

		rdev = devm_regulator_register(dev, &s2mpb02_regulators[i],
					       &cfg);
		if (IS_ERR(rdev)) {
			of_node_put(regs_np);
			return dev_err_probe(dev, PTR_ERR(rdev),
					     "Failed to register %s\n",
					     s2mpb02_regulators[i].name);
		}
		count++;
	}

	of_node_put(regs_np);
	dev_info(dev, "s2mpb02: registered %d LDO regulators\n", count);
	return 0;
}

static int s2mpb02_leds_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s2mpb02_led_priv *priv;
	struct fwnode_handle *torch_node;
	unsigned int chip_id = 0;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	i2c_set_clientdata(client, priv);

	priv->regmap = devm_regmap_init_i2c(client, &s2mpb02_regmap_config);
	if (IS_ERR(priv->regmap))
		return dev_err_probe(dev, PTR_ERR(priv->regmap),
				     "Failed to initialize regmap\n");

	ret = regmap_read(priv->regmap, S2MPB02_REG_ID, &chip_id);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read S2MPB02 ID\n");

	dev_info(dev, "s2mpb02: chip_id=0x%02x\n", chip_id);

	regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_CTRL1,
			   S2MPB02_FLED_LV_EN_MASK | S2MPB02_FLED_EN_MODE_MASK,
			   S2MPB02_FLED_OFF);
	regmap_update_bits(priv->regmap, S2MPB02_REG_FLED_TIME1,
			   S2MPB02_TORCH_TIME_MASK, S2MPB02_TORCH_TIME_MASK);

	torch_node = device_get_named_child_node(dev, "torch");
	if (torch_node) {
		priv->torch_gpio = devm_fwnode_gpiod_get_index(dev, torch_node,
							       "torch1", 0,
							       GPIOD_OUT_LOW,
							       "s2mpb02-torch1");
		fwnode_handle_put(torch_node);
		if (PTR_ERR(priv->torch_gpio) == -ENOENT)
			priv->torch_gpio = NULL;
	} else {
		priv->torch_gpio = devm_gpiod_get_optional(dev, "torch1",
							   GPIOD_OUT_LOW);
	}

	if (IS_ERR(priv->torch_gpio))
		return dev_err_probe(dev, PTR_ERR(priv->torch_gpio),
				     "Failed to get torch1 GPIO\n");

	priv->torch_cdev.name = "white:torch";
	priv->torch_cdev.max_brightness = S2MPB02_TORCH_CUR_MASK;
	priv->torch_cdev.brightness_set_blocking = s2mpb02_torch_set;

	ret = devm_led_classdev_register(dev, &priv->torch_cdev);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to register torch LED\n");

	return s2mpb02_register_regulators(priv);
}

static const struct i2c_device_id s2mpb02_id[] = {
	{ "s2mpb02mfd" },
	{ "s2mpb02" },
	{}
};
MODULE_DEVICE_TABLE(i2c, s2mpb02_id);

static const struct of_device_id s2mpb02_of_match[] = {
	{ .compatible = "s2mpb02,s2mpb02mfd" },
	{ .compatible = "samsung,s2mpb02" },
	{}
};
MODULE_DEVICE_TABLE(of, s2mpb02_of_match);

static struct i2c_driver s2mpb02_leds_driver = {
	.driver = {
		.name = "leds-s2mpb02",
		.of_match_table = s2mpb02_of_match,
	},
	.id_table = s2mpb02_id,
	.probe = s2mpb02_leds_probe,
};
module_i2c_driver(s2mpb02_leds_driver);

MODULE_DESCRIPTION("Samsung S2MPB02 Flash/Torch LED Driver");
MODULE_LICENSE("GPL");
