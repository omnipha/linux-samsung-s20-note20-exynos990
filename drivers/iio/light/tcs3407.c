// SPDX-License-Identifier: GPL-2.0-only
/*
 * ams TCS3407/TCS3408 ambient light and color sensor IIO driver.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regulator/consumer.h>

#define TCS3407_REG_ENABLE	0x80
#define TCS3407_REG_ATIME	0x81
#define TCS3407_REG_CFG1	0x90
#define TCS3407_REG_REVID	0x91
#define TCS3407_REG_ID		0x92
#define TCS3407_REG_STATUS	0x93
#define TCS3407_REG_ASTATUS	0x94
#define TCS3407_REG_ADATA0L	0x95

#define TCS3407_ENABLE_PON	BIT(0)
#define TCS3407_ENABLE_AEN	BIT(1)
#define TCS3407_CFG1_AGAIN_MASK	GENMASK(4, 0)

#define TCS3407_ID_TCS3407	0x18
#define TCS3407_ID_TCS3408	0x1c

struct tcs3407_data {
	struct i2c_client *client;
	struct mutex lock;
	u8 atime;
	u8 gain_sel;
};

/* Gain multipliers corresponding to CFG1 AGAIN selectors 1..10 (1x..512x). */
static const int tcs3407_gains[] = {
	1, 2, 4, 8, 16, 32, 64, 128, 256, 512,
};

#define TCS3407_INTENSITY_CHAN(_color, _idx) {				\
	.type = IIO_INTENSITY,						\
	.modified = 1,							\
	.channel2 = IIO_MOD_LIGHT_##_color,				\
	.address = TCS3407_REG_ADATA0L + (_idx) * 2,			\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),			\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_CALIBSCALE) |	\
				    BIT(IIO_CHAN_INFO_INT_TIME),	\
}

static const struct iio_chan_spec tcs3407_channels[] = {
	{
		.type = IIO_LIGHT,
		.address = TCS3407_REG_ADATA0L,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
		.info_mask_shared_by_all = BIT(IIO_CHAN_INFO_INT_TIME),
	},
	TCS3407_INTENSITY_CHAN(CLEAR, 0),
	TCS3407_INTENSITY_CHAN(RED, 1),
	TCS3407_INTENSITY_CHAN(GREEN, 2),
	TCS3407_INTENSITY_CHAN(BLUE, 3),
};

static int tcs3407_read_channel(struct tcs3407_data *data, u8 reg, int *val)
{
	u8 buf[2];
	int ret;

	guard(mutex)(&data->lock);
	/* Read ASTATUS first to latch consistent 16-bit channel data if needed. */
	i2c_smbus_read_byte_data(data->client, TCS3407_REG_ASTATUS);
	ret = i2c_smbus_read_i2c_block_data(data->client, reg, sizeof(buf), buf);
	if (ret < 0)
		return ret;
	if (ret != sizeof(buf))
		return -EIO;

	*val = buf[0] | (buf[1] << 8);
	return 0;
}

static int tcs3407_read_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int *val, int *val2, long mask)
{
	struct tcs3407_data *data = iio_priv(indio_dev);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = tcs3407_read_channel(data, chan->address, val);
		return ret ? ret : IIO_VAL_INT;
	case IIO_CHAN_INFO_CALIBSCALE:
		if (data->gain_sel < 1 || data->gain_sel > ARRAY_SIZE(tcs3407_gains))
			return -EINVAL;
		*val = tcs3407_gains[data->gain_sel - 1];
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_INT_TIME:
		*val = 0;
		*val2 = (data->atime + 1) * 2780;
		return IIO_VAL_INT_PLUS_MICRO;
	default:
		return -EINVAL;
	}
}

static int tcs3407_write_raw(struct iio_dev *indio_dev,
			     struct iio_chan_spec const *chan,
			     int val, int val2, long mask)
{
	struct tcs3407_data *data = iio_priv(indio_dev);
	int i, ret;

	guard(mutex)(&data->lock);
	switch (mask) {
	case IIO_CHAN_INFO_CALIBSCALE:
		if (val2 != 0)
			return -EINVAL;
		for (i = 0; i < ARRAY_SIZE(tcs3407_gains); i++) {
			if (val == tcs3407_gains[i]) {
				u8 sel = i + 1;

				ret = i2c_smbus_write_byte_data(data->client,
								TCS3407_REG_CFG1,
								sel);
				if (ret < 0)
					return ret;
				data->gain_sel = sel;
				return 0;
			}
		}
		return -EINVAL;
	case IIO_CHAN_INFO_INT_TIME:
		if (val != 0 || val2 < 2780 || val2 > 256 * 2780)
			return -EINVAL;
		i = clamp_t(int, val2 / 2780 - 1, 0, 255);
		ret = i2c_smbus_write_byte_data(data->client, TCS3407_REG_ATIME, i);
		if (ret < 0)
			return ret;
		data->atime = i;
		return 0;
	default:
		return -EINVAL;
	}
}

static const struct iio_info tcs3407_info = {
	.read_raw = tcs3407_read_raw,
	.write_raw = tcs3407_write_raw,
};

static void tcs3407_powerdown(void *ptr)
{
	struct i2c_client *client = ptr;

	i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE, 0);
}

static int tcs3407_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct tcs3407_data *data;
	int id, rev, ret;

	ret = devm_regulator_get_enable_optional(dev, "vio");
	if (ret < 0 && ret != -ENODEV)
		return dev_err_probe(dev, ret, "failed to enable vio supply\n");

	ret = devm_regulator_get_enable_optional(dev, "vdd");
	if (ret < 0 && ret != -ENODEV)
		return dev_err_probe(dev, ret, "failed to enable vdd supply\n");

	msleep(5);

	id = i2c_smbus_read_byte_data(client, TCS3407_REG_ID);
	if (id < 0)
		return dev_err_probe(dev, id, "failed to read chip ID\n");

	rev = i2c_smbus_read_byte_data(client, TCS3407_REG_REVID);
	if (rev < 0)
		return dev_err_probe(dev, rev, "failed to read revision ID\n");

	if (id == 0x00 || id == 0xff)
		return dev_err_probe(dev, -ENODEV, "invalid chip ID 0x%02x\n", id);

	if (id != TCS3407_ID_TCS3407 && id != TCS3407_ID_TCS3408)
		dev_warn(dev, "unexpected ams ID 0x%02x (rev 0x%02x)\n", id, rev);
	else
		dev_info(dev, "tcs3407: id=0x%02x rev=0x%02x\n", id, rev);

	indio_dev = devm_iio_device_alloc(dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->client = client;
	data->atime = 0x1d;	/* ~83 ms integration time */
	data->gain_sel = 4;	/* 8x gain */
	mutex_init(&data->lock);

	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE,
					TCS3407_ENABLE_PON);
	if (ret < 0)
		return ret;

	fsleep(3000);

	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_ATIME, data->atime);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_CFG1, data->gain_sel);
	if (ret < 0)
		return ret;

	ret = i2c_smbus_write_byte_data(client, TCS3407_REG_ENABLE,
					TCS3407_ENABLE_PON | TCS3407_ENABLE_AEN);
	if (ret < 0)
		return ret;

	ret = devm_add_action_or_reset(dev, tcs3407_powerdown, client);
	if (ret)
		return ret;

	indio_dev->info = &tcs3407_info;
	indio_dev->name = "tcs3407";
	indio_dev->channels = tcs3407_channels;
	indio_dev->num_channels = ARRAY_SIZE(tcs3407_channels);
	indio_dev->modes = INDIO_DIRECT_MODE;

	return devm_iio_device_register(dev, indio_dev);
}

static const struct of_device_id tcs3407_of_match[] = {
	{ .compatible = "ams,tcs3407" },
	{ .compatible = "ams,tcs3408" },
	{ }
};
MODULE_DEVICE_TABLE(of, tcs3407_of_match);

static const struct i2c_device_id tcs3407_id[] = {
	{ "tcs3407" },
	{ "tcs3408" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tcs3407_id);

static struct i2c_driver tcs3407_driver = {
	.driver = {
		.name = "tcs3407",
		.of_match_table = tcs3407_of_match,
	},
	.probe = tcs3407_probe,
	.id_table = tcs3407_id,
};
module_i2c_driver(tcs3407_driver);

MODULE_DESCRIPTION("ams TCS3407/TCS3408 ambient light and color sensor");
MODULE_LICENSE("GPL");
