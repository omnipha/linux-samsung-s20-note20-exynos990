// SPDX-License-Identifier: GPL-2.0
/*
 * MAX77705 USB Type-C role detection for Exynos 990 (Galaxy S20 FE / Note20 Ultra).
 *
 * The MAX77705's USB-C block runs CC/PD autonomously in firmware. This driver
 * follows it: on the PMIC interrupt it reads the CC/PD status registers,
 * steers the dwc3 dual-role controller through its USB role switch, turns
 * the charger's OTG VBUS boost on while we are the power source, and exposes
 * /sys/class/typec/port0.
 *
 * Register map from the vendor kernel (include/linux/usb/typec/maxim/max77705.h).
 */
#include <linux/bitfield.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/usb/role.h>
#include <linux/usb/typec.h>

#define PMIC_REG_INTSRC		0x22
#define PMIC_REG_INTSRC_MASK	0x23
#define  INTSRC_CHG		BIT(0)
#define  INTSRC_TOP		BIT(1)
#define  INTSRC_FG		BIT(2)
#define  INTSRC_USBC		BIT(3)

#define USBC_I2C_ADDR		0x25
#define USBC_REG_UIC_HW_REV	0x00
#define USBC_REG_UIC_FW_REV	0x01
#define USBC_REG_UIC_INT	0x02
#define USBC_REG_CC_INT		0x03
#define USBC_REG_PD_INT		0x04
#define USBC_REG_VDM_INT	0x05
#define USBC_REG_USBC_STATUS1	0x06
#define USBC_REG_BC_STATUS	0x08
#define  BC_VBUSDET		BIT(7)
#define  BC_CHGTYP		GENMASK(1, 0)
#define USBC_REG_CC_STATUS0	0x0a
#define  CC_PINSTAT		GENMASK(7, 6)
#define  CC_ISTAT		GENMASK(5, 4)
#define  CC_VCNSTAT		BIT(3)
#define  CC_STAT		GENMASK(2, 0)
#define USBC_REG_CC_STATUS1	0x0b
#define USBC_REG_PD_STATUS0	0x0c
#define USBC_REG_PD_STATUS1	0x0d
#define  PD_DATAROLE_DFP	BIT(7)
#define  PD_PSRDY		BIT(4)
#define USBC_REG_UIC_INT_M	0x0e
#define USBC_REG_CC_INT_M	0x0f
#define USBC_REG_PD_INT_M	0x10
#define USBC_REG_VDM_INT_M	0x11
/* opcode mailbox: [opcode, data...] at AP_DATAOUT0, 0x00 at AP_DATAOUT32 to
 * commit, APCmdResI (UIC_INT bit7) when the reply is in AP_DATAIN0... */
#define USBC_REG_AP_DATAOUT0	0x21
#define USBC_REG_AP_DATAOUT32	0x41
#define USBC_REG_AP_DATAIN0	0x51
#define  UIC_INT_APCMDRESI	BIT(7)
#define OPCODE_SAMSUNG_FACTORY_TEST	0x54	/* 0: firmware auto-VBUS off, AP controls VBUS */
#define OPCODE_SET_ALTERNATEMODE	0x55	/* 1: source role blocked ("host block"), 3: source + VDM enabled */
#define OPCODE_SAMSUNG_FW_AUTOIBUS	0x57	/* 1: firmware on, auto input-current off */
#define OPCODE_CTRL1_W			0x06	/* MUIC USB switch: NoBCComp[7] RCPS[6] D+[5:3] D-[2:0] */
#define  CTRL1_COM_USB			0x09	/* D+/D- -> AP USB, position follows BC1.2 result (sink default) */
#define  CTRL1_COM_USB_MANUAL		0x89	/* D+/D- -> AP USB unconditionally (needed as source: no BC1.2 runs) */

enum ccstat {
	CC_NO_CONNECTION = 0,
	CC_SINK,
	CC_SOURCE,
	CC_AUDIO_ACCESSORY,
	CC_DEBUG_ACCESSORY,
	CC_ERROR,
	CC_DISABLED,
	CC_RFU,
};

static const char * const ccstat_names[] = {
	"none", "sink", "source", "audio-acc", "debug-acc", "error", "disabled", "rfu",
};

struct r8s_typec {
	struct device *dev;
	struct i2c_client *top;
	struct i2c_client *usbc;
	struct usb_role_switch *sw;
	struct regulator *vbus;
	struct typec_port *port;
	struct typec_partner *partner;
	struct mutex lock;
	struct dentry *dbg;
	bool vbus_on;
	enum usb_role role;
	u8 ccstat, cc0, cc1, pd0, pd1, bc;
	unsigned int irqs;
};

static int rd(struct i2c_client *c, u8 reg)
{
	return i2c_smbus_read_byte_data(c, reg);
}

static int wr(struct i2c_client *c, u8 reg, u8 val)
{
	return i2c_smbus_write_byte_data(c, reg, val);
}

/* Send one opcode with a single data byte and return the reply data byte. */
static int r8s_typec_opcode(struct r8s_typec *d, u8 opcode, u8 data)
{
	u8 buf[2] = { opcode, data };
	int ret, i, uic = 0;

	ret = i2c_smbus_write_i2c_block_data(d->usbc, USBC_REG_AP_DATAOUT0, 2, buf);
	if (ret < 0)
		return ret;
	ret = wr(d->usbc, USBC_REG_AP_DATAOUT32, 0x00);
	if (ret < 0)
		return ret;
	for (i = 0; i < 40; i++) {
		usleep_range(2000, 3000);
		uic = rd(d->usbc, USBC_REG_UIC_INT);
		if (uic < 0 || (uic & UIC_INT_APCMDRESI))
			break;
	}
	ret = i2c_smbus_read_i2c_block_data(d->usbc, USBC_REG_AP_DATAIN0, 2, buf);
	if (ret < 0)
		return ret;
	if (buf[0] != opcode)
		return -EIO;
	return buf[1];
}

/*
 * The vendor driver's boot-time firmware setup. Without the SET_ALTERNATEMODE
 * = 3 write the firmware keeps the source role blocked (Samsung's "host
 * block"): it reports CC pin activity but never attaches as source.
 */
static void r8s_typec_fw_init(struct r8s_typec *d)
{
	static const u8 seq[][2] = {
		{ OPCODE_SAMSUNG_FACTORY_TEST, 0x00 },
		{ OPCODE_SAMSUNG_FW_AUTOIBUS, 0x01 },
		{ OPCODE_SET_ALTERNATEMODE, 0x03 },
		{ OPCODE_CTRL1_W, CTRL1_COM_USB },
	};
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(seq); i++) {
		ret = r8s_typec_opcode(d, seq[i][0], seq[i][1]);
		if (ret < 0)
			dev_warn(d->dev, "opcode %02x %02x failed: %d\n", seq[i][0], seq[i][1], ret);
		else
			dev_dbg(d->dev, "opcode %02x %02x -> %02x\n", seq[i][0], seq[i][1], ret);
	}
}

static void r8s_typec_set_vbus(struct r8s_typec *d, bool on)
{
	int ret;

	if (!d->vbus || d->vbus_on == on)
		return;
	ret = on ? regulator_enable(d->vbus) : regulator_disable(d->vbus);
	if (ret)
		dev_err(d->dev, "VBUS %s failed: %d\n", on ? "on" : "off", ret);
	else
		d->vbus_on = on;
}

static void r8s_typec_sync_class(struct r8s_typec *d, enum usb_role role, bool source)
{
	bool connected = (d->ccstat == CC_SINK || d->ccstat == CC_SOURCE ||
			  d->ccstat == CC_AUDIO_ACCESSORY || d->ccstat == CC_DEBUG_ACCESSORY);
	enum typec_pwr_opmode opmode = TYPEC_PWR_MODE_USB;

	if (!d->port)
		return;

	typec_set_pwr_role(d->port, source ? TYPEC_SOURCE : TYPEC_SINK);
	typec_set_vconn_role(d->port, (d->cc0 & CC_VCNSTAT) ? TYPEC_SOURCE : TYPEC_SINK);
	typec_set_data_role(d->port, role == USB_ROLE_HOST ? TYPEC_HOST : TYPEC_DEVICE);

	if (d->pd1 & PD_PSRDY) {
		opmode = TYPEC_PWR_MODE_PD;
	} else {
		switch (FIELD_GET(CC_ISTAT, d->cc0)) {
		case 2:
			opmode = TYPEC_PWR_MODE_1_5A;
			break;
		case 3:
			opmode = TYPEC_PWR_MODE_3_0A;
			break;
		default:
			opmode = TYPEC_PWR_MODE_USB;
			break;
		}
	}
	typec_set_pwr_opmode(d->port, opmode);

	if (connected && !d->partner) {
		struct typec_partner_desc desc = {
			.usb_pd = !!(d->pd1 & PD_PSRDY),
			.accessory = d->ccstat == CC_AUDIO_ACCESSORY ? TYPEC_ACCESSORY_AUDIO :
				     d->ccstat == CC_DEBUG_ACCESSORY ? TYPEC_ACCESSORY_DEBUG :
				     TYPEC_ACCESSORY_NONE,
		};
		struct typec_partner *p = typec_register_partner(d->port, &desc);

		if (!IS_ERR(p))
			d->partner = p;
	} else if (!connected && d->partner) {
		typec_unregister_partner(d->partner);
		d->partner = NULL;
	}
}

static void r8s_typec_apply(struct r8s_typec *d)
{
	enum usb_role role;
	bool source = d->ccstat == CC_SOURCE;

	if (d->ccstat == CC_NO_CONNECTION || d->ccstat >= CC_ERROR)
		role = USB_ROLE_NONE;
	else if (d->ccstat == CC_AUDIO_ACCESSORY || d->ccstat == CC_DEBUG_ACCESSORY)
		role = USB_ROLE_NONE;
	else if (d->pd1 & PD_PSRDY)
		role = (d->pd1 & PD_DATAROLE_DFP) ? USB_ROLE_HOST : USB_ROLE_DEVICE;
	else
		role = source ? USB_ROLE_HOST : USB_ROLE_DEVICE;

	/* VBUS before host mode on attach, after device mode on detach */
	if (source)
		r8s_typec_set_vbus(d, true);
	if (role != d->role) {
		int ret;

		/*
		 * The MAX77705's internal D+/D- switch only closes on a BC1.2
		 * result in its default mode; as the source nothing runs BC1.2,
		 * so the host would never see the device. Force the USB path
		 * while we are host, back to the BC1.2-following default after.
		 */
		if (role == USB_ROLE_HOST)
			r8s_typec_opcode(d, OPCODE_CTRL1_W, CTRL1_COM_USB_MANUAL);
		ret = usb_role_switch_set_role(d->sw, role);
		if (ret)
			dev_err(d->dev, "role switch -> %d failed: %d\n", role, ret);
		else
			d->role = role;
		if (role != USB_ROLE_HOST)
			r8s_typec_opcode(d, OPCODE_CTRL1_W, CTRL1_COM_USB);
	}
	if (!source)
		r8s_typec_set_vbus(d, false);

	r8s_typec_sync_class(d, role, source);
}

static int r8s_typec_read_status(struct r8s_typec *d)
{
	int cc0, cc1, pd0, pd1, bc;

	cc0 = rd(d->usbc, USBC_REG_CC_STATUS0);
	cc1 = rd(d->usbc, USBC_REG_CC_STATUS1);
	pd0 = rd(d->usbc, USBC_REG_PD_STATUS0);
	pd1 = rd(d->usbc, USBC_REG_PD_STATUS1);
	bc = rd(d->usbc, USBC_REG_BC_STATUS);
	if (cc0 < 0 || cc1 < 0 || pd0 < 0 || pd1 < 0 || bc < 0)
		return -EIO;
	d->cc0 = cc0; d->cc1 = cc1; d->pd0 = pd0; d->pd1 = pd1; d->bc = bc;
	d->ccstat = cc0 & CC_STAT;
	return 0;
}

static void r8s_typec_update(struct r8s_typec *d, const char *why)
{
	u8 prev_cc = d->ccstat, prev_pd1 = d->pd1;

	mutex_lock(&d->lock);
	if (r8s_typec_read_status(d)) {
		dev_err(d->dev, "status read failed\n");
		goto out;
	}
	if (d->ccstat != prev_cc || (d->pd1 ^ prev_pd1) & PD_DATAROLE_DFP)
		dev_info(d->dev, "%s: cc=%s pin=%lu rp=%lu vconn=%d dfp=%d psrdy=%d vbus=%d chgtyp=%lu\n",
			 why, ccstat_names[d->ccstat],
			 FIELD_GET(CC_PINSTAT, d->cc0), FIELD_GET(CC_ISTAT, d->cc0),
			 !!(d->cc0 & CC_VCNSTAT), !!(d->pd1 & PD_DATAROLE_DFP),
			 !!(d->pd1 & PD_PSRDY), !!(d->bc & BC_VBUSDET),
			 FIELD_GET(BC_CHGTYP, d->bc));
	r8s_typec_apply(d);
out:
	mutex_unlock(&d->lock);
}

static irqreturn_t r8s_typec_irq(int irq, void *data)
{
	struct r8s_typec *d = data;
	int src, uic, cc, pd, vdm;

	d->irqs++;
	src = rd(d->top, PMIC_REG_INTSRC);
	/* reading the USB-C interrupt registers clears them */
	uic = rd(d->usbc, USBC_REG_UIC_INT);
	cc = rd(d->usbc, USBC_REG_CC_INT);
	pd = rd(d->usbc, USBC_REG_PD_INT);
	vdm = rd(d->usbc, USBC_REG_VDM_INT);
	dev_dbg(d->dev, "irq: src=%02x uic=%02x cc=%02x pd=%02x vdm=%02x\n", src, uic, cc, pd, vdm);
	if (src < 0)
		return IRQ_NONE;
	r8s_typec_update(d, "irq");
	return IRQ_HANDLED;
}

static int r8s_typec_state_show(struct seq_file *s, void *unused)
{
	struct r8s_typec *d = s->private;

	mutex_lock(&d->lock);
	seq_printf(s, "ccstat %u (%s)\ncc_status0 %02x\ncc_status1 %02x\npd_status0 %02x\npd_status1 %02x\nbc_status %02x\n",
		   d->ccstat, ccstat_names[d->ccstat], d->cc0, d->cc1, d->pd0, d->pd1, d->bc);
	seq_printf(s, "role %d\nvbus %d\nirqs %u\nintsrc %02x mask %02x\nint_m %02x %02x %02x %02x\n",
		   d->role, d->vbus_on, d->irqs,
		   rd(d->top, PMIC_REG_INTSRC), rd(d->top, PMIC_REG_INTSRC_MASK),
		   rd(d->usbc, USBC_REG_UIC_INT_M), rd(d->usbc, USBC_REG_CC_INT_M),
		   rd(d->usbc, USBC_REG_PD_INT_M), rd(d->usbc, USBC_REG_VDM_INT_M));
	mutex_unlock(&d->lock);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(r8s_typec_state);

static int r8s_typec_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct typec_capability cap = {
		.type = TYPEC_PORT_DRP,
		.data = TYPEC_PORT_DRD,
		.revision = 0x0130,
		.pd_revision = 0x0300,
		.prefer_role = TYPEC_NO_PREFERRED_ROLE,
		.accessory = { TYPEC_ACCESSORY_AUDIO, TYPEC_ACCESSORY_DEBUG },
		.fwnode = dev_fwnode(dev),
	};
	struct r8s_typec *d;
	int ret, hw, fw;

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->dev = dev;
	d->top = client;
	d->role = USB_ROLE_NONE;
	mutex_init(&d->lock);
	i2c_set_clientdata(client, d);

	d->usbc = devm_i2c_new_dummy_device(dev, client->adapter, USBC_I2C_ADDR);
	if (IS_ERR(d->usbc))
		return dev_err_probe(dev, PTR_ERR(d->usbc), "no USB-C dummy client\n");

	d->sw = usb_role_switch_get(dev);
	if (IS_ERR(d->sw))
		return dev_err_probe(dev, PTR_ERR(d->sw), "no USB role switch\n");

	d->vbus = devm_regulator_get_optional(dev, "vbus");
	if (IS_ERR(d->vbus)) {
		if (PTR_ERR(d->vbus) == -ENODEV) {
			d->vbus = NULL;
			dev_warn(dev, "no vbus-supply: host mode without VBUS\n");
		} else {
			ret = PTR_ERR(d->vbus);
			goto put_sw;
		}
	}

	hw = rd(d->usbc, USBC_REG_UIC_HW_REV);
	fw = rd(d->usbc, USBC_REG_UIC_FW_REV);
	if (hw < 0 || fw < 0) {
		ret = dev_err_probe(dev, -EIO, "USB-C block not responding\n");
		goto put_sw;
	}

	cap.driver_data = d;
	d->port = typec_register_port(dev, &cap);
	if (IS_ERR(d->port)) {
		ret = PTR_ERR(d->port);
		d->port = NULL;
		goto put_sw;
	}

	/* only the USB-C block may pull the PMIC IRQ line; the charger and the
	 * fuel gauge are polled by their own drivers */
	wr(d->top, PMIC_REG_INTSRC_MASK, INTSRC_CHG | INTSRC_TOP | INTSRC_FG);
	wr(d->usbc, USBC_REG_UIC_INT_M, 0x04);	/* vendor init: mask DCDTmo */
	wr(d->usbc, USBC_REG_CC_INT_M, 0x20);	/* vendor init: mask AttachSrcErr */
	wr(d->usbc, USBC_REG_PD_INT_M, 0x00);
	wr(d->usbc, USBC_REG_VDM_INT_M, 0xff);	/* no alternate modes */
	r8s_typec_fw_init(d);
	/* clear whatever is pending, then sync to the current attach state */
	rd(d->usbc, USBC_REG_UIC_INT);
	rd(d->usbc, USBC_REG_CC_INT);
	rd(d->usbc, USBC_REG_PD_INT);
	rd(d->usbc, USBC_REG_VDM_INT);
	d->ccstat = 0xff;
	r8s_typec_update(d, "probe");

	if (client->irq > 0) {
		ret = devm_request_threaded_irq(dev, client->irq, NULL, r8s_typec_irq,
						IRQF_ONESHOT, "max77705-typec", d);
		if (ret) {
			dev_err_probe(dev, ret, "irq request failed\n");
			goto unreg_port;
		}
		device_init_wakeup(dev, true);
		if (enable_irq_wake(client->irq))
			dev_warn(dev, "could not mark irq %d as wake source\n", client->irq);
	} else {
		dev_warn(dev, "no interrupt: attach state read once at probe only\n");
	}

	d->dbg = debugfs_create_dir("max77705-typec", NULL);
	debugfs_create_file("state", 0444, d->dbg, d, &r8s_typec_state_fops);
	dev_info(dev, "MAX77705 USB-C hw %02x fw %02x, irq %d, vbus %s\n", hw, fw, client->irq,
		 d->vbus ? "regulator" : "none");
	return 0;

unreg_port:
	if (d->partner)
		typec_unregister_partner(d->partner);
	typec_unregister_port(d->port);
put_sw:
	usb_role_switch_put(d->sw);
	return ret;
}

static void r8s_typec_remove(struct i2c_client *client)
{
	struct r8s_typec *d = i2c_get_clientdata(client);

	debugfs_remove_recursive(d->dbg);
	r8s_typec_set_vbus(d, false);
	if (d->partner)
		typec_unregister_partner(d->partner);
	typec_unregister_port(d->port);
	usb_role_switch_put(d->sw);
}

static const struct of_device_id r8s_typec_of_match[] = {
	{ .compatible = "maxim,max77705-typec-r8s" },
	{ .compatible = "maxim,max77705-typec-c2s" },
	{ }
};
MODULE_DEVICE_TABLE(of, r8s_typec_of_match);

static struct i2c_driver r8s_typec_driver = {
	.driver = {
		.name = "max77705-typec-r8s",
		.of_match_table = r8s_typec_of_match,
	},
	.probe = r8s_typec_probe,
	.remove = r8s_typec_remove,
};
module_i2c_driver(r8s_typec_driver);

MODULE_DESCRIPTION("MAX77705 USB Type-C role detection (Exynos 990)");
MODULE_LICENSE("GPL");
