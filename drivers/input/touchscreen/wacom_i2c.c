// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Wacom Penabled Driver for I2C
 *
 * Copyright (c) 2011 - 2013 Tatsunosuke Tobita, Wacom.
 * <tobita.tatsunosuke@wacom.co.jp>
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/input.h>
#include <linux/input/touchscreen.h>
#include <linux/i2c.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/unaligned.h>

/* Bitmasks (for data[3]) */
#define WACOM_TIP_SWITCH	BIT(0)
#define WACOM_BARREL_SWITCH	BIT(1)
#define WACOM_ERASER		BIT(2)
#define WACOM_INVERT		BIT(3)
#define WACOM_BARREL_SWITCH_2	BIT(4)
#define WACOM_IN_PROXIMITY	BIT(5)

/* Registers */
#define WACOM_COMMAND_LSB	0x04
#define WACOM_COMMAND_MSB	0x00

#define WACOM_DATA_LSB		0x05
#define WACOM_DATA_MSB		0x00

/* Report types */
#define REPORT_FEATURE		0x30

/* Requests / operations */
#define OPCODE_GET_REPORT	0x02

#define WACOM_QUERY_REPORT	3
#define WACOM_QUERY_SIZE	19

/* Samsung W90xx EMR I2C protocol */
#define WACOM_SAMSUNG_CMD_QUERY		0x2a
#define WACOM_SAMSUNG_CMD_SAMPLERATE	0x31
#define WACOM_SAMSUNG_QUERY_HEADER	0x0f
#define WACOM_SAMSUNG_QUERY_SIZE	15
#define WACOM_SAMSUNG_COORD_SIZE	16
#define WACOM_SAMSUNG_PKT_COORD		0x01
#define WACOM_SAMSUNG_PKT_MASK		0x0f
#define WACOM_SAMSUNG_COORD_RDY		BIT(7)
#define WACOM_SAMSUNG_COORD_RUBBER	BIT(6)
#define WACOM_SAMSUNG_COORD_STYLUS	BIT(5)
#define WACOM_SAMSUNG_COORD_TOUCH	BIT(4)

struct wacom_features {
	int x_max;
	int y_max;
	int pressure_max;
	int max_x_tilt;
	int max_y_tilt;
	int max_height;
	u16 fw_version;
};

struct wacom_protocol {
	int (*query)(struct i2c_client *client, struct wacom_features *features);
	irqreturn_t (*irq)(int irq, void *dev_id);
	unsigned int power_on_delay_ms;
	bool samsung_emr;
};

struct wacom_i2c {
	struct i2c_client *client;
	struct input_dev *input;
	const struct wacom_protocol *proto;
	struct wacom_features features;
	struct touchscreen_properties prop;
	struct gpio_desc *pdct_gpio;
	u8 data[WACOM_QUERY_SIZE];
	bool prox;
	int tool;
};

static ssize_t pdct_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct wacom_i2c *wac_i2c = dev_get_drvdata(dev);

	if (!wac_i2c->pdct_gpio)
		return -ENODEV;

	return sysfs_emit(buf, "%d\n",
			  gpiod_get_value_cansleep(wac_i2c->pdct_gpio));
}
static DEVICE_ATTR_RO(pdct);

static struct attribute *wacom_i2c_attrs[] = {
	&dev_attr_pdct.attr,
	NULL
};
static const struct attribute_group wacom_i2c_group = {
	.attrs = wacom_i2c_attrs,
};

static int wacom_query_device(struct i2c_client *client,
			      struct wacom_features *features)
{
	u8 get_query_data_cmd[] = {
		WACOM_COMMAND_LSB,
		WACOM_COMMAND_MSB,
		REPORT_FEATURE | WACOM_QUERY_REPORT,
		OPCODE_GET_REPORT,
		WACOM_DATA_LSB,
		WACOM_DATA_MSB,
	};
	u8 data[WACOM_QUERY_SIZE];
	int ret;

	struct i2c_msg msgs[] = {
		/* Request reading of feature ReportID: 3 (Pen Query Data) */
		{
			.addr = client->addr,
			.flags = 0,
			.len = sizeof(get_query_data_cmd),
			.buf = get_query_data_cmd,
		},
		{
			.addr = client->addr,
			.flags = I2C_M_RD,
			.len = sizeof(data),
			.buf = data,
		},
	};

	ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;
	if (ret != ARRAY_SIZE(msgs))
		return -EIO;

	features->x_max = get_unaligned_le16(&data[3]);
	features->y_max = get_unaligned_le16(&data[5]);
	features->pressure_max = get_unaligned_le16(&data[11]);
	features->fw_version = get_unaligned_le16(&data[13]);

	dev_dbg(&client->dev,
		"x_max:%d, y_max:%d, pressure:%d, fw:%d\n",
		features->x_max, features->y_max,
		features->pressure_max, features->fw_version);

	return 0;
}

static int wacom_samsung_query(struct i2c_client *client,
			       struct wacom_features *features)
{
	u8 cmd = WACOM_SAMSUNG_CMD_QUERY;
	u8 query[WACOM_SAMSUNG_QUERY_SIZE];
	int ret, attempt;

	for (attempt = 0; attempt < 3; attempt++) {
		ret = i2c_master_send(client, &cmd, 1);
		if (ret < 0)
			return ret;

		msleep(20);

		ret = i2c_master_recv(client, query, sizeof(query));
		if (ret < 0)
			return ret;
		if (ret != sizeof(query))
			return -EIO;

		if (query[0] == WACOM_SAMSUNG_QUERY_HEADER)
			break;
	}

	if (query[0] != WACOM_SAMSUNG_QUERY_HEADER) {
		dev_err(&client->dev, "unexpected query header 0x%02x\n", query[0]);
		return -ENODEV;
	}

	features->x_max = get_unaligned_be16(&query[1]);
	features->y_max = get_unaligned_be16(&query[3]);
	features->pressure_max = get_unaligned_be16(&query[5]);
	features->fw_version = get_unaligned_be16(&query[7]);
	features->max_x_tilt = query[11];
	features->max_y_tilt = query[12];
	features->max_height = query[13];

	dev_info(&client->dev,
		 "w90xx: x_max=%d y_max=%d pressure=%d fw=0x%04x mpu=0x%02x bl=0x%02x\n",
		 features->x_max, features->y_max, features->pressure_max,
		 features->fw_version, query[9], query[10]);

	return 0;
}

static irqreturn_t wacom_samsung_irq(int irq, void *dev_id)
{
	struct wacom_i2c *wac_i2c = dev_id;
	struct input_dev *input = wac_i2c->input;
	u8 *data = wac_i2c->data;
	unsigned int x, y, pressure, height;
	int tilt_x, tilt_y;
	bool rdy, touch, stylus;
	int ret;

	ret = i2c_master_recv(wac_i2c->client, data, WACOM_SAMSUNG_COORD_SIZE);
	if (ret < 0)
		return IRQ_HANDLED;

	if ((data[0] & WACOM_SAMSUNG_PKT_MASK) != WACOM_SAMSUNG_PKT_COORD)
		return IRQ_HANDLED;

	rdy = !!(data[0] & WACOM_SAMSUNG_COORD_RDY);
	if (!rdy) {
		if (wac_i2c->prox) {
			input_report_abs(input, ABS_PRESSURE, 0);
			input_report_key(input, BTN_STYLUS, 0);
			input_report_key(input, BTN_TOUCH, 0);
			input_report_abs(input, ABS_DISTANCE, 0);
			input_report_key(input, wac_i2c->tool, 0);
			input_sync(input);
			wac_i2c->prox = false;
		}
		return IRQ_HANDLED;
	}

	x = get_unaligned_be16(&data[1]);
	y = get_unaligned_be16(&data[3]);
	if (x > wac_i2c->features.x_max || y > wac_i2c->features.y_max)
		return IRQ_HANDLED;

	touch = !!(data[0] & WACOM_SAMSUNG_COORD_TOUCH);
	stylus = !!(data[0] & WACOM_SAMSUNG_COORD_STYLUS);
	pressure = ((u16)(data[5] & 0x0f) << 8) | data[6];
	height = data[7];
	tilt_x = (s8)data[8];
	tilt_y = (s8)data[9];

	if (wac_i2c->prop.invert_x)
		tilt_x = -tilt_x;
	if (wac_i2c->prop.invert_y)
		tilt_y = -tilt_y;
	if (wac_i2c->prop.swap_x_y)
		swap(tilt_x, tilt_y);

	if (!wac_i2c->prox) {
		wac_i2c->tool = (data[0] & WACOM_SAMSUNG_COORD_RUBBER) ?
			BTN_TOOL_RUBBER : BTN_TOOL_PEN;
		wac_i2c->prox = true;
	}

	touchscreen_report_pos(input, &wac_i2c->prop, x, y, false);
	input_report_key(input, BTN_STYLUS, stylus);
	input_report_key(input, BTN_TOUCH, touch);
	input_report_abs(input, ABS_PRESSURE, pressure);
	input_report_abs(input, ABS_DISTANCE, height);
	input_report_abs(input, ABS_TILT_X, tilt_x);
	input_report_abs(input, ABS_TILT_Y, tilt_y);
	input_report_key(input, wac_i2c->tool, 1);
	input_sync(input);

	return IRQ_HANDLED;
}

static irqreturn_t wacom_i2c_irq(int irq, void *dev_id)
{
	struct wacom_i2c *wac_i2c = dev_id;
	struct input_dev *input = wac_i2c->input;
	u8 *data = wac_i2c->data;
	unsigned int x, y, pressure;
	unsigned char tsw, f1, f2, ers;
	int error;

	error = i2c_master_recv(wac_i2c->client,
				wac_i2c->data, sizeof(wac_i2c->data));
	if (error < 0)
		goto out;

	tsw = data[3] & WACOM_TIP_SWITCH;
	ers = data[3] & WACOM_ERASER;
	f1 = data[3] & WACOM_BARREL_SWITCH;
	f2 = data[3] & WACOM_BARREL_SWITCH_2;
	x = le16_to_cpup((__le16 *)&data[4]);
	y = le16_to_cpup((__le16 *)&data[6]);
	pressure = le16_to_cpup((__le16 *)&data[8]);

	if (!wac_i2c->prox)
		wac_i2c->tool = (data[3] & (WACOM_ERASER | WACOM_INVERT)) ?
			BTN_TOOL_RUBBER : BTN_TOOL_PEN;

	wac_i2c->prox = data[3] & WACOM_IN_PROXIMITY;

	input_report_key(input, BTN_TOUCH, tsw || ers);
	input_report_key(input, wac_i2c->tool, wac_i2c->prox);
	input_report_key(input, BTN_STYLUS, f1);
	input_report_key(input, BTN_STYLUS2, f2);
	input_report_abs(input, ABS_X, x);
	input_report_abs(input, ABS_Y, y);
	input_report_abs(input, ABS_PRESSURE, pressure);
	input_sync(input);

out:
	return IRQ_HANDLED;
}

static int wacom_i2c_open(struct input_dev *dev)
{
	struct wacom_i2c *wac_i2c = input_get_drvdata(dev);
	struct i2c_client *client = wac_i2c->client;

	enable_irq(client->irq);

	if (wac_i2c->proto->samsung_emr) {
		u8 cmd = WACOM_SAMSUNG_CMD_SAMPLERATE;

		i2c_master_send(client, &cmd, 1);
	}

	return 0;
}

static void wacom_i2c_close(struct input_dev *dev)
{
	struct wacom_i2c *wac_i2c = input_get_drvdata(dev);
	struct i2c_client *client = wac_i2c->client;

	disable_irq(client->irq);
}

static void wacom_i2c_disable_avdd(void *data)
{
	regulator_disable(data);
}

static const struct wacom_protocol wacom_generic_proto = {
	.query = wacom_query_device,
	.irq = wacom_i2c_irq,
	.power_on_delay_ms = 50,
};

static const struct wacom_protocol wacom_samsung_proto = {
	.query = wacom_samsung_query,
	.irq = wacom_samsung_irq,
	.power_on_delay_ms = 200,
	.samsung_emr = true,
};

static int wacom_i2c_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	const struct wacom_protocol *proto;
	struct wacom_i2c *wac_i2c;
	struct input_dev *input;
	struct regulator *avdd;
	struct gpio_desc *fwe_gpio;
	struct wacom_features features = { 0 };
	int error;

	proto = device_get_match_data(dev);
	if (!proto)
		proto = &wacom_generic_proto;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
		dev_err(dev, "i2c_check_functionality error\n");
		return -EIO;
	}

	avdd = devm_regulator_get_optional(dev, "avdd");
	if (IS_ERR(avdd)) {
		if (PTR_ERR(avdd) != -ENODEV)
			return PTR_ERR(avdd);
		avdd = NULL;
	} else {
		error = regulator_enable(avdd);
		if (error)
			return error;
		error = devm_add_action_or_reset(dev, wacom_i2c_disable_avdd, avdd);
		if (error)
			return error;
	}

	fwe_gpio = devm_gpiod_get_optional(dev, "fwe", GPIOD_OUT_LOW);
	if (IS_ERR(fwe_gpio))
		return PTR_ERR(fwe_gpio);
	if (avdd || fwe_gpio)
		msleep(proto->power_on_delay_ms);

	error = proto->query(client, &features);
	if (error)
		return error;

	wac_i2c = devm_kzalloc(dev, sizeof(*wac_i2c), GFP_KERNEL);
	if (!wac_i2c)
		return -ENOMEM;

	wac_i2c->client = client;
	wac_i2c->proto = proto;
	wac_i2c->features = features;
	i2c_set_clientdata(client, wac_i2c);

	wac_i2c->pdct_gpio = devm_gpiod_get_optional(dev, "pdct", GPIOD_IN);
	if (IS_ERR(wac_i2c->pdct_gpio))
		return PTR_ERR(wac_i2c->pdct_gpio);
	if (wac_i2c->pdct_gpio) {
		dev_info(dev, "pdct=%d\n",
			 gpiod_get_value_cansleep(wac_i2c->pdct_gpio));
		error = devm_device_add_group(dev, &wacom_i2c_group);
		if (error)
			return error;
	}

	input = devm_input_allocate_device(dev);
	if (!input)
		return -ENOMEM;

	wac_i2c->input = input;

	input->name = "Wacom I2C Digitizer";
	input->id.bustype = BUS_I2C;
	input->id.vendor = 0x56a;
	input->id.version = features.fw_version;
	input->open = wacom_i2c_open;
	input->close = wacom_i2c_close;

	input->evbit[0] |= BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);

	__set_bit(BTN_TOOL_PEN, input->keybit);
	__set_bit(BTN_TOOL_RUBBER, input->keybit);
	__set_bit(BTN_STYLUS, input->keybit);
	__set_bit(BTN_STYLUS2, input->keybit);
	__set_bit(BTN_TOUCH, input->keybit);

	input_set_abs_params(input, ABS_X, 0, features.x_max, 0, 0);
	input_set_abs_params(input, ABS_Y, 0, features.y_max, 0, 0);
	input_set_abs_params(input, ABS_PRESSURE,
			     0, features.pressure_max, 0, 0);

	if (proto->samsung_emr) {
		__set_bit(INPUT_PROP_DIRECT, input->propbit);
		input_abs_set_res(input, ABS_X, 100);
		input_abs_set_res(input, ABS_Y, 100);
		input_set_abs_params(input, ABS_DISTANCE,
				     0, features.max_height, 0, 0);
		input_set_abs_params(input, ABS_TILT_X,
				     -features.max_x_tilt, features.max_x_tilt, 0, 0);
		input_set_abs_params(input, ABS_TILT_Y,
				     -features.max_y_tilt, features.max_y_tilt, 0, 0);
		input_abs_set_res(input, ABS_TILT_X, 57);
		input_abs_set_res(input, ABS_TILT_Y, 57);
	}

	touchscreen_parse_properties(input, false, &wac_i2c->prop);

	input_set_drvdata(input, wac_i2c);

	error = devm_request_threaded_irq(dev, client->irq, NULL, proto->irq,
					  IRQF_ONESHOT, "wacom_i2c", wac_i2c);
	if (error) {
		dev_err(dev, "Failed to request IRQ: %d\n", error);
		return error;
	}

	/* Disable the IRQ, we'll enable it in wac_i2c_open() */
	disable_irq(client->irq);

	error = input_register_device(wac_i2c->input);
	if (error) {
		dev_err(dev, "Failed to register input device: %d\n", error);
		return error;
	}

	return 0;
}

static int wacom_i2c_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	disable_irq(client->irq);

	return 0;
}

static int wacom_i2c_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);

	enable_irq(client->irq);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(wacom_i2c_pm, wacom_i2c_suspend, wacom_i2c_resume);

static const struct i2c_device_id wacom_i2c_id[] = {
	{ "WAC_I2C_EMR" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, wacom_i2c_id);

static const struct of_device_id wacom_i2c_of_match[] = {
	{ .compatible = "wacom,w90xx", .data = &wacom_samsung_proto },
	{ .compatible = "wacom,generic", .data = &wacom_generic_proto },
	{ }
};
MODULE_DEVICE_TABLE(of, wacom_i2c_of_match);

static struct i2c_driver wacom_i2c_driver = {
	.driver	= {
		.name	= "wacom_i2c",
		.of_match_table = wacom_i2c_of_match,
		.pm	= pm_sleep_ptr(&wacom_i2c_pm),
	},

	.probe		= wacom_i2c_probe,
	.id_table	= wacom_i2c_id,
};
module_i2c_driver(wacom_i2c_driver);

MODULE_AUTHOR("Tatsunosuke Tobita <tobita.tatsunosuke@wacom.co.jp>");
MODULE_DESCRIPTION("WACOM EMR I2C Driver");
MODULE_LICENSE("GPL");
