// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal SPI probe & runtime-PM driver for ST VL53L5 ToF laser AF sensor
 * (Galaxy Note20 Ultra c2s, issue #41).
 */

#include <linux/delay.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/spi/spi.h>

#define VL53L5_REG_DEVICE_ID		0x0000
#define VL53L5_REG_PAGE_SELECT		0x7fff
#define VL53L5_PAGE_SYS			0x00
#define VL53L5_PAGE_DEFAULT		0x02
#define VL53L5_SPI_WRITE_MASK		0x80

static const char * const vl53l5_supply_names[] = {
	"vio",
	"vdd",
};

#define VL53L5_NUM_SUPPLIES	ARRAY_SIZE(vl53l5_supply_names)

struct vl53l5_spi {
	struct spi_device *spi;
	struct regulator_bulk_data supplies[VL53L5_NUM_SUPPLIES];
};

static int vl53l5_write_u8(struct spi_device *spi, u16 reg, u8 val)
{
	u8 tx[3] = {
		((reg >> 8) & 0x7f) | VL53L5_SPI_WRITE_MASK,
		reg & 0xff,
		val,
	};

	return spi_write(spi, tx, sizeof(tx));
}

static int vl53l5_read_bytes(struct spi_device *spi, u16 reg, u8 *buf, size_t len)
{
	u8 tx[2] = {
		(reg >> 8) & 0x7f,
		reg & 0xff,
	};

	return spi_write_then_read(spi, tx, sizeof(tx), buf, len);
}

static int vl53l5_identify(struct vl53l5_spi *vl53)
{
	struct spi_device *spi = vl53->spi;
	struct device *dev = &spi->dev;
	u8 id[2] = {};
	int ret;

	ret = vl53l5_write_u8(spi, VL53L5_REG_PAGE_SELECT, VL53L5_PAGE_SYS);
	if (ret) {
		dev_err(dev, "failed to select page 0: %d\n", ret);
		return ret;
	}

	ret = vl53l5_read_bytes(spi, VL53L5_REG_DEVICE_ID, id, sizeof(id));
	if (ret) {
		dev_err(dev, "failed to read device ID: %d\n", ret);
		return ret;
	}

	ret = vl53l5_write_u8(spi, VL53L5_REG_PAGE_SELECT, VL53L5_PAGE_DEFAULT);
	if (ret) {
		dev_err(dev, "failed to restore default page: %d\n", ret);
		return ret;
	}

	if (id[0] == 0x00 || id[0] == 0xff) {
		dev_err(dev, "invalid VL53L5 device_id=0x%02x rev_id=0x%02x\n",
			id[0], id[1]);
		return -ENODEV;
	}

	dev_info(dev, "identified VL53L5 device_id=0x%02x rev_id=0x%02x\n",
		 id[0], id[1]);
	return 0;
}

static int vl53l5_power_on(struct device *dev)
{
	struct vl53l5_spi *vl53 = dev_get_drvdata(dev);
	int ret;

	ret = regulator_bulk_enable(VL53L5_NUM_SUPPLIES, vl53->supplies);
	if (ret)
		return ret;

	usleep_range(10000, 12000);
	return 0;
}

static int vl53l5_power_off(struct device *dev)
{
	struct vl53l5_spi *vl53 = dev_get_drvdata(dev);

	return regulator_bulk_disable(VL53L5_NUM_SUPPLIES, vl53->supplies);
}

static int vl53l5_runtime_resume(struct device *dev)
{
	struct vl53l5_spi *vl53 = dev_get_drvdata(dev);
	int ret;

	ret = vl53l5_power_on(dev);
	if (ret)
		return ret;

	ret = vl53l5_identify(vl53);
	if (ret)
		vl53l5_power_off(dev);

	return ret;
}

static int vl53l5_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct vl53l5_spi *vl53;
	unsigned int i;
	int ret;

	spi->mode = SPI_MODE_3;
	spi->bits_per_word = 8;
	ret = spi_setup(spi);
	if (ret)
		return dev_err_probe(dev, ret, "failed to setup SPI\n");

	vl53 = devm_kzalloc(dev, sizeof(*vl53), GFP_KERNEL);
	if (!vl53)
		return -ENOMEM;

	vl53->spi = spi;
	spi_set_drvdata(spi, vl53);

	for (i = 0; i < VL53L5_NUM_SUPPLIES; i++)
		vl53->supplies[i].supply = vl53l5_supply_names[i];

	ret = devm_regulator_bulk_get(dev, VL53L5_NUM_SUPPLIES, vl53->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get supplies\n");

	ret = vl53l5_power_on(dev);
	if (ret)
		return ret;

	ret = vl53l5_identify(vl53);
	if (ret) {
		vl53l5_power_off(dev);
		return ret;
	}

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_idle(dev);

	return 0;
}

static void vl53l5_remove(struct spi_device *spi)
{
	struct device *dev = &spi->dev;

	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev)) {
		vl53l5_power_off(dev);
		pm_runtime_set_suspended(dev);
	}
}

static const struct dev_pm_ops vl53l5_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(pm_runtime_force_suspend,
				pm_runtime_force_resume)
	SET_RUNTIME_PM_OPS(vl53l5_power_off, vl53l5_runtime_resume, NULL)
};

static const struct of_device_id vl53l5_of_match[] = {
	{ .compatible = "st,vl53l5" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, vl53l5_of_match);

static const struct spi_device_id vl53l5_id[] = {
	{ "vl53l5" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(spi, vl53l5_id);

static struct spi_driver vl53l5_spi_driver = {
	.driver = {
		.name = "vl53l5-spi",
		.pm = &vl53l5_pm_ops,
		.of_match_table = vl53l5_of_match,
	},
	.probe = vl53l5_probe,
	.remove = vl53l5_remove,
	.id_table = vl53l5_id,
};
module_spi_driver(vl53l5_spi_driver);

MODULE_DESCRIPTION("ST VL53L5 ToF laser AF SPI probe driver");
MODULE_LICENSE("GPL");
