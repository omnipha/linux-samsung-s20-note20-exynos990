// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos Shannon 5123 CP boot GPIO controller for Galaxy Note20 Ultra (c2s).
 *
 * Boot-inert by design: probe() acquires all CP control/status GPIOs with
 * GPIOD_ASIS and performs no pin direction or level changes at boot. Power
 * sequencing is triggered exclusively post-boot via sysfs opt-in.
 */

#include <linux/arm-smccc.h>
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/if_arp.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/of_reserved_mem.h>
#include <linux/pci.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/sizes.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

/* Exynos990 EL2 S2MPU HVC constants for HSI2 (PCIe2 modem), matching stock exynos-s2mpu. */
#define EXYNOS_HVC_SET_S2MPU		0xc6000100UL
#define EXYNOS_S2MPU_MODEM_VID		0UL
#define EXYNOS_S2MPU_HSI2_INDEX		25UL
#define EXYNOS_S2MPU_HSI2_ARG1		((EXYNOS_S2MPU_MODEM_VID << 16) | \
					 EXYNOS_S2MPU_HSI2_INDEX)
#define EXYNOS_S2MPU_NO_ACCESS		0UL
#define EXYNOS_S2MPU_READ_WRITE		3UL

/* Stock Shannon 5123 / cpif mailbox offsets inside cp_rmem (cpboot_shmem). */
#define CPBOOT_MBOX_AP2CP_MSG		0x0400U
#define CPBOOT_MBOX_CP2AP_MSG		0x0404U
#define CPBOOT_MBOX_AP2CP_STATUS	0x0408U
#define CPBOOT_MBOX_CP2AP_STATUS	0x040cU
#define CPBOOT_MBOX_AP2CP_KERNELTIME	0x0424U
#define CPBOOT_MBOX_MAP_SIZE		0x0430U

/* ap2cp_united_status (0x408) bitfields (from cpif DT). */
#define CPBOOT_SBI_AP_STATUS_SHIFT	1
#define CPBOOT_SBI_AP_STATUS_MASK	0xfU
#define CPBOOT_SBI_PDA_ACTIVE_BIT	BIT(5)
#define CPBOOT_SBI_AP_DS_DET_SHIFT	14
#define CPBOOT_SBI_AP_DS_DET_MASK	0x3U
#define CPBOOT_SBI_AP_UART_NOTI_SHIFT	16
#define CPBOOT_SBI_AP_UART_NOTI_MASK	0x1U
#define CPBOOT_SBI_LCD_STATUS_SHIFT	27
#define CPBOOT_SBI_LCD_STATUS_MASK	0x1U
#define CPBOOT_SBI_LCD_STATUS_BIT	BIT(CPBOOT_SBI_LCD_STATUS_SHIFT)

/* cp2ap_united_status (0x40c) bitfields (from cpif DT). */
#define CPBOOT_SBI_CP_STATUS_SHIFT	1
#define CPBOOT_SBI_CP_STATUS_MASK	0xfU
#define CPBOOT_SBI_LTE_ACTIVE_SHIFT	5
#define CPBOOT_SBI_LTE_ACTIVE_MASK	0x1U
#define CPBOOT_SBI_CP2AP_WK_SHIFT	6
#define CPBOOT_SBI_CP2AP_WK_MASK	0x1U
#define CPBOOT_SBI_DS_DET_SHIFT		14
#define CPBOOT_SBI_DS_DET_MASK		0x3U
#define CPBOOT_SBI_CRASH_TYPE_SHIFT	23
#define CPBOOT_SBI_CRASH_TYPE_MASK	0xfU
#define CPBOOT_SBI_RAT_MODE_SHIFT	26
#define CPBOOT_SBI_RAT_MODE_MASK	0x3fU

/* ap2cp_kerneltime (0x424) bitfields (from cpif DT). */
#define CPBOOT_KTIME_SEC_SHIFT		20
#define CPBOOT_KTIME_SEC_MASK		0xfffU
#define CPBOOT_KTIME_USEC_MASK		0xfffffU

/* BAR0 + 0x60000 AP->CP doorbell bits (from cpif DT). */
#define CPBOOT_DB_AP2CP_MSG		BIT(0)
#define CPBOOT_DB_AP2CP_WAKEUP		BIT(1)
#define CPBOOT_DB_AP2CP_STATUS		BIT(2)
#define CPBOOT_DB_AP2CP_ACTIVE		BIT(3)
#define CPBOOT_DB_AP2CP_LCD_STATUS	BIT(4)
#define CPBOOT_DB_AP2CP_PCIE_LINK_ACK	BIT(14)
#define CPBOOT_DB_AP2CP_UART_NOTI	BIT(15)

static int cpboot_sbd_ring_doorbell(u32 val);

enum cpboot_gpio_id {
	CPBOOT_CP_PWR_ON = 0,
	CPBOOT_NRESET_N,
	CPBOOT_PDA_ACTIVE,
	CPBOOT_AP2CP_WAKE,
	CPBOOT_CP_PS_HOLD,
	CPBOOT_PHONE_ACTIVE,
	CPBOOT_CP2AP_WAKE,
	CPBOOT_NUM_GPIOS,
};

static const char * const cpboot_gpio_names[CPBOOT_NUM_GPIOS] = {
	[CPBOOT_CP_PWR_ON]    = "cp-pwr-on",
	[CPBOOT_NRESET_N]     = "nreset-n",
	[CPBOOT_PDA_ACTIVE]   = "pda-active",
	[CPBOOT_AP2CP_WAKE]   = "ap2cp-wake",
	[CPBOOT_CP_PS_HOLD]   = "cp-ps-hold",
	[CPBOOT_PHONE_ACTIVE] = "phone-active",
	[CPBOOT_CP2AP_WAKE]   = "cp2ap-wake",
};

enum cpboot_rmem_id {
	CPBOOT_RMEM_SHMEM = 0,
	CPBOOT_RMEM_PKTPROC,
	CPBOOT_NUM_RMEM,
};

static const char * const cpboot_rmem_names[CPBOOT_NUM_RMEM] = {
	[CPBOOT_RMEM_SHMEM]   = "cpboot_shmem",
	[CPBOOT_RMEM_PKTPROC] = "cpboot_pktproc",
};

struct exynos_cpboot_ctrl;

struct cpboot_rmem_dev {
	struct exynos_cpboot_ctrl *ctrl;
	struct miscdevice misc;
	struct resource res;
	bool res_valid;
	void __iomem *base;
	unsigned int open_cnt;
};

#define CPBOOT_SBD_NUM_CH		19
#define CPBOOT_SBD_HDR_OFF		0x0800
#define CPBOOT_SBD_RP_OFF		0x0940
#define CPBOOT_SBD_ATTR_OFF		0x09e0
#define CPBOOT_SBD_HDR_END		CPBOOT_SBD_DATA_OFF
#define CPBOOT_SBD_DATA_OFF		0x008000
#define CPBOOT_SBD_RX_QUEUE_MAX		1024
#define CPBOOT_SBD_MIN_SHMEM_SIZE	0x700000

struct cpboot_sbd_ch_cfg {
	u16 ch_id;
	u16 ul_slots;
	u16 dl_slots;
	u16 buf_size;
	bool is_netdev;
	const char *dev_name;
};

static const struct cpboot_sbd_ch_cfg cpboot_sbd_cfgs[CPBOOT_SBD_NUM_CH] = {
	{ .ch_id = 235, .ul_slots = 16, .dl_slots = 32,  .buf_size = 4096, .dev_name = "umts_ipc0" },
	{ .ch_id = 245, .ul_slots = 16, .dl_slots = 512, .buf_size = 2048, .dev_name = "umts_rfs0" },
	{ .ch_id = 244, .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .dev_name = "ipc_loopback0" },
	{ .ch_id = 0,   .ul_slots = 512, .dl_slots = 1024, .buf_size = 2048, .dev_name = "umts_multipdp" },
	{ .ch_id = 10,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet0" },
	{ .ch_id = 236, .ul_slots = 16, .dl_slots = 32,  .buf_size = 4096, .dev_name = "umts_ipc1" },
	{ .ch_id = 25,  .ul_slots = 16, .dl_slots = 16,  .buf_size = 2048, .dev_name = "umts_router" },
	{ .ch_id = 28,  .ul_slots = 16, .dl_slots = 128, .buf_size = 2048, .dev_name = "umts_dm0" },
	{ .ch_id = 1,   .ul_slots = 32, .dl_slots = 64,  .buf_size = 2048, .dev_name = "umts_csd" },
	{ .ch_id = 35,  .ul_slots = 16, .dl_slots = 16,  .buf_size = 2048, .dev_name = "umts_cass" },
	{ .ch_id = 11,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet1" },
	{ .ch_id = 12,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet2" },
	{ .ch_id = 13,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet3" },
	{ .ch_id = 14,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet4" },
	{ .ch_id = 15,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet5" },
	{ .ch_id = 16,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet6" },
	{ .ch_id = 17,  .ul_slots = 16, .dl_slots = 32,  .buf_size = 2048, .is_netdev = true, .dev_name = "rmnet7" },
	{ .ch_id = 33,  .ul_slots = 16, .dl_slots = 128, .buf_size = 2048, .dev_name = "smd4" },
	{ .ch_id = 26,  .ul_slots = 16, .dl_slots = 128, .buf_size = 2048, .dev_name = "umts_ciq0" },
};

struct cpboot_sbd_pkt {
	struct list_head node;
	size_t len;
	u8 data[];
};

struct cpboot_sbd;

struct cpboot_sbd_ch {
	struct cpboot_sbd *sbd;
	const struct cpboot_sbd_ch_cfg *cfg;
	unsigned int idx;
	u32 ul_attr_off;
	u32 dl_attr_off;
	u32 ul_buf_off;
	u32 dl_buf_off;
	u32 ul_data_off;
	u32 dl_data_off;
	struct miscdevice misc;
	struct net_device *netdev;
	bool registered;
	spinlock_t q_lock;
	struct list_head rx_list;
	unsigned int rx_qlen;
	wait_queue_head_t rx_wq;
	wait_queue_head_t ul_wq;
	u16 dl_tail_shadow;
	u16 ul_head_shadow;
	u64 rx_frames;
	u64 tx_frames;
	u64 rx_drops;
};

struct cpboot_rmnet_priv {
	struct cpboot_sbd_ch *ch;
};

struct cpboot_sbd {
	struct exynos_cpboot_ctrl *ctrl;
	struct mutex enable_lock;
	struct mutex ctrl_lock;
	spinlock_t tx_lock;
	struct mutex rx_lock;
	void __iomem *base;
	resource_size_t size;
	bool enabled;
	unsigned int open_cnt;
	struct work_struct rx_work;
	struct cpboot_sbd_ch ch[CPBOOT_SBD_NUM_CH];
};

struct cpboot_pktproc {
	struct exynos_cpboot_ctrl *ctrl;
	struct mutex lock;
	void __iomem *base;
	resource_size_t size;
	bool enabled;
	u32 ap_rear;
	struct work_struct rx_work;
	u64 rx_pkts;
	u64 rx_drops;
};

#define CPBOOT_PKTPROC_CP_BASE		0x28000000U
#define CPBOOT_PKTPROC_CP2AP_INTR	4U
#define CPBOOT_PKTPROC_INFO		(1U | (CPBOOT_PKTPROC_CP2AP_INTR << 8))
#define CPBOOT_PKTPROC_DESC_OFF		0x100U
#define CPBOOT_PKTPROC_NUM_DESC		4096U
#define CPBOOT_PKTPROC_DESC_SIZE	16U
#define CPBOOT_PKTPROC_DATA_OFF		0x100000U
#define CPBOOT_PKTPROC_SLOT_SIZE	2048U
#define CPBOOT_PKTPROC_INIT_BYTES	(CPBOOT_PKTPROC_DESC_OFF + \
					 CPBOOT_PKTPROC_NUM_DESC * \
					 CPBOOT_PKTPROC_DESC_SIZE)
#define CPBOOT_PKTPROC_MIN_BYTES	(CPBOOT_PKTPROC_DATA_OFF + \
					 CPBOOT_PKTPROC_NUM_DESC * \
					 CPBOOT_PKTPROC_SLOT_SIZE)

static void cpboot_pktproc_fill_sktbuf(void __iomem *base, u32 idx)
{
	u32 off = CPBOOT_PKTPROC_DESC_OFF + idx * CPBOOT_PKTPROC_DESC_SIZE;
	u32 p_data = CPBOOT_PKTPROC_CP_BASE + CPBOOT_PKTPROC_DATA_OFF +
		     idx * CPBOOT_PKTPROC_SLOT_SIZE;

	/*
	 * DT sets pktproc_desc_mode=1 (SKTBUF): Shannon MAIN ignores +0x0c and
	 * relies on each 16-byte descriptor carrying a valid 64-bit CP data
	 * address inside cp_rmem_2 + data_rgn_offset (0x28100000 + ...).
	 */
	writel(p_data, base + off + 0x00);
	writel(0, base + off + 0x04);
	writel(0, base + off + 0x08);
	writel(0, base + off + 0x0c);
}

#define CPBOOT_EVENT_IRQ_LIMIT		2048U

enum cpboot_event_irq_id {
	CPBOOT_EVT_CP_PS_HOLD = 0,
	CPBOOT_EVT_PHONE_ACTIVE,
	CPBOOT_EVT_CP2AP_WAKE,
	CPBOOT_NUM_EVT_IRQS,
};

struct cpboot_event_irq {
	struct exynos_cpboot_ctrl *ctrl;
	unsigned int gpio_idx;
	const char *name;
	int irq;
	bool requested;
	atomic_t total;
	atomic_t rise;
	atomic_t fall;
	atomic_t storm_disabled;
};

struct exynos_cpboot_ctrl {
	struct device *dev;
	struct gpio_desc *gpios[CPBOOT_NUM_GPIOS];
	struct pinctrl *pinctrl;
	struct pinctrl_state *pinctrl_active;
	struct mutex lock;
	unsigned int power_state;
	bool pinctrl_selected;
	bool s2mpu_granted;
	struct cpboot_rmem_dev rmem[CPBOOT_NUM_RMEM];
	struct cpboot_sbd sbd;
	struct cpboot_pktproc pktproc;
	wait_queue_head_t msi_wq;
	atomic64_t msi_seq;
	struct cpboot_event_irq evt_irqs[CPBOOT_NUM_EVT_IRQS];
	struct work_struct evt_notify_work;
	struct work_struct mbox_notify_work;
};

static void cpboot_sbd_disable(struct exynos_cpboot_ctrl *ctrl);
static void cpboot_pktproc_disable(struct exynos_cpboot_ctrl *ctrl);

static bool cpboot_pci_optin;
static DEFINE_SPINLOCK(cpboot_sbd_pci_lock);
static struct exynos_cpboot_ctrl *cpboot_sbd_ctrl;
static struct shannon_cpboot_pci *cpboot_sbd_pci;

static void cpboot_read_vals(struct exynos_cpboot_ctrl *ctrl,
			     int vals[CPBOOT_NUM_GPIOS])
{
	int i;

	for (i = 0; i < CPBOOT_NUM_GPIOS; i++)
		vals[i] = gpiod_get_value_cansleep(ctrl->gpios[i]);
}

static void cpboot_poll_cp2ap(struct exynos_cpboot_ctrl *ctrl)
{
	int ps_hold = 0, phone_active = 0, cp2ap_wake = 0;
	bool ps_hold_logged = false;
	int i;

	for (i = 0; i < 50; i++) {
		ps_hold = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]);
		phone_active = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PHONE_ACTIVE]);
		cp2ap_wake = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP2AP_WAKE]);
		if (ps_hold > 0 && !ps_hold_logged) {
			dev_info(ctrl->dev,
				 "cp_ps_hold asserted high at +%d ms (phone_active=%d cp2ap_wake=%d)\n",
				 (i + 1) * 10, phone_active, cp2ap_wake);
			ps_hold_logged = true;
		}
		msleep(10);
	}

	dev_info(ctrl->dev,
		 "post-sequence CP2AP lines at +500 ms: cp_ps_hold=%d phone_active=%d cp2ap_wake=%d\n",
		 ps_hold, phone_active, cp2ap_wake);
}

static void cpboot_evt_notify_work(struct work_struct *work)
{
	struct exynos_cpboot_ctrl *ctrl =
		container_of(work, struct exynos_cpboot_ctrl, evt_notify_work);

	sysfs_notify(&ctrl->dev->kobj, NULL, "cp_events");
}

static void cpboot_mbox_notify_work(struct work_struct *work)
{
	struct exynos_cpboot_ctrl *ctrl =
		container_of(work, struct exynos_cpboot_ctrl, mbox_notify_work);

	sysfs_notify(&ctrl->dev->kobj, NULL, "cp_mbox");
}

static irqreturn_t cpboot_event_irq_thread(int irq, void *data)
{
	struct cpboot_event_irq *eirq = data;
	struct exynos_cpboot_ctrl *ctrl = eirq->ctrl;
	int total = atomic_inc_return(&eirq->total);
	int val = gpiod_get_value_cansleep(ctrl->gpios[eirq->gpio_idx]);

	if (val > 0)
		atomic_inc(&eirq->rise);
	else if (val == 0)
		atomic_inc(&eirq->fall);

	if (total > CPBOOT_EVENT_IRQ_LIMIT) {
		if (!atomic_xchg(&eirq->storm_disabled, 1)) {
			disable_irq_nosync(irq);
			dev_warn(ctrl->dev,
				 "%s IRQ %d storm guard tripped at %d edges\n",
				 eirq->name, irq, total);
		}
	} else if (total <= 8) {
		dev_info(ctrl->dev, "%s IRQ %d edge val=%d total=%d\n",
			 eirq->name, irq, val, total);
	} else if ((eirq->gpio_idx == CPBOOT_PHONE_ACTIVE ||
		    eirq->gpio_idx == CPBOOT_CP_PS_HOLD) &&
		   val == 0 && READ_ONCE(ctrl->power_state)) {
		dev_warn_ratelimited(ctrl->dev,
				     "%s dropped while power_state=1 (total=%d)\n",
				     eirq->name, total);
	}

	schedule_work(&ctrl->evt_notify_work);
	return IRQ_HANDLED;
}

static void cpboot_request_event_irqs(struct exynos_cpboot_ctrl *ctrl)
{
	unsigned int i;

	for (i = 0; i < CPBOOT_NUM_EVT_IRQS; i++) {
		struct cpboot_event_irq *eirq = &ctrl->evt_irqs[i];
		int irq, ret;

		if (eirq->requested)
			continue;

		atomic_set(&eirq->total, 0);
		atomic_set(&eirq->rise, 0);
		atomic_set(&eirq->fall, 0);
		atomic_set(&eirq->storm_disabled, 0);

		irq = gpiod_to_irq(ctrl->gpios[eirq->gpio_idx]);
		if (irq <= 0) {
			dev_warn(ctrl->dev, "%s gpiod_to_irq failed: %d\n",
				 eirq->name, irq);
			continue;
		}

		ret = request_threaded_irq(irq, NULL, cpboot_event_irq_thread,
					   IRQF_TRIGGER_RISING |
					   IRQF_TRIGGER_FALLING |
					   IRQF_ONESHOT,
					   eirq->name, eirq);
		if (ret) {
			dev_warn(ctrl->dev, "failed to request %s IRQ %d: %d\n",
				 eirq->name, irq, ret);
			continue;
		}

		eirq->irq = irq;
		eirq->requested = true;
	}
}

static void cpboot_free_event_irqs(struct exynos_cpboot_ctrl *ctrl)
{
	unsigned int i;

	for (i = 0; i < CPBOOT_NUM_EVT_IRQS; i++) {
		struct cpboot_event_irq *eirq = &ctrl->evt_irqs[i];

		if (!eirq->requested)
			continue;

		free_irq(eirq->irq, eirq);
		eirq->requested = false;
		eirq->irq = 0;
	}
	cancel_work_sync(&ctrl->evt_notify_work);
}

static int cpboot_power_off(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	WRITE_ONCE(ctrl->power_state, 0);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		goto out_free;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_CP_PWR_ON], 0);
	if (ret)
		goto out_free;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_PDA_ACTIVE], 0);
	if (ret)
		goto out_free;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], 0);
	if (ret)
		goto out_free;

	dev_info(ctrl->dev, "CP powered off (nreset_n=0 cp_pwr_on=0 pda_active=0)\n");
out_free:
	cpboot_free_event_irqs(ctrl);
	cancel_work_sync(&ctrl->mbox_notify_work);
	return ret;
}

static int cpboot_ensure_active_pinctrl(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	if (ctrl->pinctrl_selected)
		return 0;

	ret = pinctrl_select_state(ctrl->pinctrl, ctrl->pinctrl_active);
	if (ret) {
		dev_err(ctrl->dev, "failed to select active pinctrl: %d\n", ret);
		return ret;
	}

	ctrl->pinctrl_selected = true;
	dev_info(ctrl->dev, "active pinctrl selected (cp_ps_hold=%d)\n",
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]));
	return 0;
}

static int cpboot_power_on(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	ret = cpboot_ensure_active_pinctrl(ctrl);
	if (ret)
		return ret;

	cpboot_request_event_irqs(ctrl);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_PDA_ACTIVE], 1);
	if (ret)
		goto err_free_irqs;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], 0);
	if (ret)
		goto err_free_irqs;
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		goto err_free_irqs;

	msleep(10);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_CP_PWR_ON], 1);
	if (ret)
		goto err_free_irqs;

	msleep(50);

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 1);
	if (ret)
		goto err_free_irqs;

	WRITE_ONCE(ctrl->power_state, 1);
	dev_info(ctrl->dev, "CP power-on sequence applied (cp_pwr_on=1 nreset_n=1 pda_active=1)\n");
	cpboot_poll_cp2ap(ctrl);
	return 0;

err_free_irqs:
	cpboot_free_event_irqs(ctrl);
	return ret;
}

static int cpboot_reset_pulse(struct exynos_cpboot_ctrl *ctrl)
{
	int ret;

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 0);
	if (ret)
		return ret;
	msleep(20);
	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_NRESET_N], 1);
	if (ret)
		return ret;

	dev_info(ctrl->dev, "CP nreset_n pulse applied\n");
	cpboot_poll_cp2ap(ctrl);
	return 0;
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	int vals[CPBOOT_NUM_GPIOS];

	mutex_lock(&ctrl->lock);
	cpboot_read_vals(ctrl, vals);
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf,
			 "power_state=%u cp_pwr_on=%d nreset_n=%d pda_active=%d ap2cp_wake=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d\n",
			 ctrl->power_state,
			 vals[CPBOOT_CP_PWR_ON], vals[CPBOOT_NRESET_N],
			 vals[CPBOOT_PDA_ACTIVE], vals[CPBOOT_AP2CP_WAKE],
			 vals[CPBOOT_CP_PS_HOLD], vals[CPBOOT_PHONE_ACTIVE],
			 vals[CPBOOT_CP2AP_WAKE]);
}

static ssize_t cp_power_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;

	mutex_lock(&ctrl->lock);
	val = ctrl->power_state;
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%u\n", val);
}

static ssize_t cp_power_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int cmd;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &cmd);
	if (ret)
		return ret;

	/* Tear down SBD/rmnet and PktProc outside ctrl->lock (RTNL/workqueue safety) */
	if (cmd == 0 || cmd == 2) {
		cpboot_sbd_disable(ctrl);
		cpboot_pktproc_disable(ctrl);
	}

	mutex_lock(&ctrl->lock);
	switch (cmd) {
	case 0:
		ret = cpboot_power_off(ctrl);
		break;
	case 1:
		ret = cpboot_power_on(ctrl);
		break;
	case 2:
		if (!ctrl->power_state) {
			ret = -EBUSY;
			break;
		}
		ret = cpboot_reset_pulse(ctrl);
		break;
	default:
		ret = -EINVAL;
		break;
	}
	mutex_unlock(&ctrl->lock);

	return ret ? ret : count;
}

static ssize_t ap2cp_wake_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	int val;

	mutex_lock(&ctrl->lock);
	val = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_AP2CP_WAKE]);
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t ap2cp_wake_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	int db_ret = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (!ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	ret = cpboot_ensure_active_pinctrl(ctrl);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_AP2CP_WAKE], val);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	if (val) {
		db_ret = cpboot_sbd_ring_doorbell(CPBOOT_DB_AP2CP_WAKEUP);
		if (db_ret && db_ret != -ENODEV) {
			mutex_unlock(&ctrl->lock);
			return db_ret;
		}
	}

	dev_info(ctrl->dev,
		 "ap2cp_wake=%u applied (db=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d)\n",
		 val, db_ret,
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP_PS_HOLD]),
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PHONE_ACTIVE]),
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP2AP_WAKE]));
	if (val)
		cpboot_poll_cp2ap(ctrl);
	mutex_unlock(&ctrl->lock);

	return count;
}

static ssize_t pcie_link_ack_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val != 1)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (!ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	ret = cpboot_sbd_ring_doorbell(CPBOOT_DB_AP2CP_PCIE_LINK_ACK);
	mutex_unlock(&ctrl->lock);
	if (ret)
		return ret;

	dev_info(ctrl->dev, "pcie_link_ack=1 applied (db=0)\n");
	return count;
}

static int cpboot_get_cp_rmem(struct device *dev, struct resource *res)
{
	int ret;

	ret = of_reserved_mem_region_to_resource(dev->of_node, 0, res);
	if (ret)
		return ret;
	if (!resource_size(res))
		return -EINVAL;
	return 0;
}

static u32 cpboot_write_kerneltime_io(void __iomem *base)
{
	struct timespec64 ts;
	u32 sec, usec, val;

	ktime_get_ts64(&ts);
	sec = (u32)ts.tv_sec & CPBOOT_KTIME_SEC_MASK;
	usec = (u32)(ts.tv_nsec / NSEC_PER_USEC) & CPBOOT_KTIME_USEC_MASK;
	val = (sec << CPBOOT_KTIME_SEC_SHIFT) | usec;
	writel(val, base + CPBOOT_MBOX_AP2CP_KERNELTIME);
	return val;
}

static int cpboot_mbox_map(struct exynos_cpboot_ctrl *ctrl,
			   void __iomem **base_out)
{
	struct resource res;
	void __iomem *base;
	int ret;

	ret = cpboot_get_cp_rmem(ctrl->dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < CPBOOT_MBOX_MAP_SIZE)
		return -EINVAL;

	base = ioremap_wc(res.start, CPBOOT_MBOX_MAP_SIZE);
	if (!base)
		return -ENOMEM;

	*base_out = base;
	return 0;
}

/* Caller must hold ctrl->lock. */
static int cpboot_mbox_rmw_status_locked(struct exynos_cpboot_ctrl *ctrl,
					 u32 mask, u32 bits, u32 doorbell,
					 u32 *new_val_out)
{
	void __iomem *base;
	u32 mbox_val;
	int ret;

	if (!ctrl->power_state)
		return -EBUSY;

	ret = cpboot_mbox_map(ctrl, &base);
	if (ret)
		return ret;

	rmb();
	mbox_val = readl(base + CPBOOT_MBOX_AP2CP_STATUS);
	mbox_val = (mbox_val & ~mask) | (bits & mask);
	writel(mbox_val, base + CPBOOT_MBOX_AP2CP_STATUS);
	wmb();
	iounmap(base);

	if (new_val_out)
		*new_val_out = mbox_val;

	return doorbell ? cpboot_sbd_ring_doorbell(doorbell) : 0;
}

static int cpboot_mbox_read_u32(struct exynos_cpboot_ctrl *ctrl, u32 off,
				u32 *val_out)
{
	void __iomem *base;
	int ret;

	mutex_lock(&ctrl->lock);
	ret = cpboot_mbox_map(ctrl, &base);
	if (!ret) {
		rmb();
		*val_out = readl(base + off);
		iounmap(base);
	}
	mutex_unlock(&ctrl->lock);

	return ret;
}

static ssize_t pda_active_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	int val;

	mutex_lock(&ctrl->lock);
	val = gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PDA_ACTIVE]);
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t pda_active_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	u32 mbox_val = 0;
	int db_ret;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (!ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	ret = cpboot_ensure_active_pinctrl(ctrl);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	ret = gpiod_direction_output(ctrl->gpios[CPBOOT_PDA_ACTIVE], val);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	db_ret = cpboot_mbox_rmw_status_locked(ctrl,
					       CPBOOT_SBI_PDA_ACTIVE_BIT,
					       val ? CPBOOT_SBI_PDA_ACTIVE_BIT : 0,
					       CPBOOT_DB_AP2CP_ACTIVE,
					       &mbox_val);
	if (db_ret && db_ret != -ENODEV) {
		mutex_unlock(&ctrl->lock);
		return db_ret;
	}
	dev_info(ctrl->dev,
		 "pda_active=%u applied (ap2cp_status=%#010x db=%d phone_active=%d cp2ap_wake=%d)\n",
		 val, mbox_val, db_ret,
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_PHONE_ACTIVE]),
		 gpiod_get_value_cansleep(ctrl->gpios[CPBOOT_CP2AP_WAKE]));
	mutex_unlock(&ctrl->lock);

	return count;
}

static ssize_t cpboot_mbox_read_field(struct device *dev, u32 shift, u32 mask,
				      char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	u32 val = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = cpboot_mbox_read_u32(ctrl, CPBOOT_MBOX_AP2CP_STATUS, &val);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%u\n", (val >> shift) & mask);
}

static ssize_t cpboot_mbox_update_status(struct device *dev, const char *buf,
					 size_t count, int base, u32 shift,
					 u32 mask, u32 doorbell,
					 const char *name)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	u32 mbox_val = 0;
	int db_ret;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, base, &val);
	if (ret)
		return ret;
	if (val > mask)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	db_ret = cpboot_mbox_rmw_status_locked(ctrl, mask << shift,
					       val << shift, doorbell,
					       &mbox_val);
	mutex_unlock(&ctrl->lock);

	if (db_ret && db_ret != -ENODEV)
		return db_ret;

	dev_info(ctrl->dev, "%s=%u applied (ap2cp_status=%#010x db=%d)\n",
		 name, val, mbox_val, db_ret);
	return count;
}

static ssize_t ap_status_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	return cpboot_mbox_read_field(dev, CPBOOT_SBI_AP_STATUS_SHIFT,
				      CPBOOT_SBI_AP_STATUS_MASK, buf);
}

static ssize_t ap_status_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	return cpboot_mbox_update_status(dev, buf, count, 0,
					 CPBOOT_SBI_AP_STATUS_SHIFT,
					 CPBOOT_SBI_AP_STATUS_MASK,
					 CPBOOT_DB_AP2CP_STATUS, "ap_status");
}

static ssize_t lcd_status_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return cpboot_mbox_read_field(dev, CPBOOT_SBI_LCD_STATUS_SHIFT,
				      CPBOOT_SBI_LCD_STATUS_MASK, buf);
}

static ssize_t lcd_status_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	return cpboot_mbox_update_status(dev, buf, count, 10,
					 CPBOOT_SBI_LCD_STATUS_SHIFT,
					 CPBOOT_SBI_LCD_STATUS_MASK,
					 CPBOOT_DB_AP2CP_LCD_STATUS,
					 "lcd_status");
}

static ssize_t ds_det_show(struct device *dev,
			   struct device_attribute *attr, char *buf)
{
	return cpboot_mbox_read_field(dev, CPBOOT_SBI_AP_DS_DET_SHIFT,
				      CPBOOT_SBI_AP_DS_DET_MASK, buf);
}

static ssize_t ds_det_store(struct device *dev,
			    struct device_attribute *attr,
			    const char *buf, size_t count)
{
	return cpboot_mbox_update_status(dev, buf, count, 0,
					 CPBOOT_SBI_AP_DS_DET_SHIFT,
					 CPBOOT_SBI_AP_DS_DET_MASK,
					 CPBOOT_DB_AP2CP_STATUS, "ds_det");
}

static ssize_t uart_noti_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	return cpboot_mbox_read_field(dev, CPBOOT_SBI_AP_UART_NOTI_SHIFT,
				      CPBOOT_SBI_AP_UART_NOTI_MASK, buf);
}

static ssize_t uart_noti_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	return cpboot_mbox_update_status(dev, buf, count, 10,
					 CPBOOT_SBI_AP_UART_NOTI_SHIFT,
					 CPBOOT_SBI_AP_UART_NOTI_MASK,
					 CPBOOT_DB_AP2CP_UART_NOTI,
					 "uart_noti");
}

static ssize_t ap2cp_msg_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	u32 val = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = cpboot_mbox_read_u32(ctrl, CPBOOT_MBOX_AP2CP_MSG, &val);
	if (ret)
		return ret;

	return sysfs_emit(buf, "%#010x\n", val);
}

static ssize_t ap2cp_msg_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	void __iomem *base;
	u32 val;
	int db_ret;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtou32(buf, 0, &val);
	if (ret)
		return ret;

	mutex_lock(&ctrl->lock);
	if (!ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	ret = cpboot_mbox_map(ctrl, &base);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	writel(val, base + CPBOOT_MBOX_AP2CP_MSG);
	wmb();
	iounmap(base);

	db_ret = cpboot_sbd_ring_doorbell(CPBOOT_DB_AP2CP_MSG);
	mutex_unlock(&ctrl->lock);

	dev_info(ctrl->dev, "ap2cp_msg=%#010x sent (db=%d)\n", val, db_ret);
	return count;
}

static ssize_t cp_mbox_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	void __iomem *base;
	u32 ap2cp_msg, cp2ap_msg, ap2cp_status, cp2ap_status, ap2cp_ktime;
	unsigned int ap_status, pda_active, ap_ds_det, ap_uart_noti, lcd_status;
	unsigned int cp_status, lte_active, cp2ap_wk, ds_det, crash_type, rat_mode;
	unsigned int kt_sec, kt_usec;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctrl->lock);
	ret = cpboot_mbox_map(ctrl, &base);
	if (ret) {
		mutex_unlock(&ctrl->lock);
		return ret;
	}

	rmb();
	ap2cp_msg = readl(base + CPBOOT_MBOX_AP2CP_MSG);
	cp2ap_msg = readl(base + CPBOOT_MBOX_CP2AP_MSG);
	ap2cp_status = readl(base + CPBOOT_MBOX_AP2CP_STATUS);
	cp2ap_status = readl(base + CPBOOT_MBOX_CP2AP_STATUS);
	ap2cp_ktime = readl(base + CPBOOT_MBOX_AP2CP_KERNELTIME);
	iounmap(base);
	mutex_unlock(&ctrl->lock);

	ap_status = (ap2cp_status >> CPBOOT_SBI_AP_STATUS_SHIFT) &
		    CPBOOT_SBI_AP_STATUS_MASK;
	pda_active = (ap2cp_status & CPBOOT_SBI_PDA_ACTIVE_BIT) ? 1U : 0U;
	ap_ds_det = (ap2cp_status >> CPBOOT_SBI_AP_DS_DET_SHIFT) &
		    CPBOOT_SBI_AP_DS_DET_MASK;
	ap_uart_noti = (ap2cp_status >> CPBOOT_SBI_AP_UART_NOTI_SHIFT) &
		       CPBOOT_SBI_AP_UART_NOTI_MASK;
	lcd_status = (ap2cp_status & CPBOOT_SBI_LCD_STATUS_BIT) ? 1U : 0U;

	cp_status = (cp2ap_status >> CPBOOT_SBI_CP_STATUS_SHIFT) &
		    CPBOOT_SBI_CP_STATUS_MASK;
	lte_active = (cp2ap_status >> CPBOOT_SBI_LTE_ACTIVE_SHIFT) &
		     CPBOOT_SBI_LTE_ACTIVE_MASK;
	cp2ap_wk = (cp2ap_status >> CPBOOT_SBI_CP2AP_WK_SHIFT) &
		   CPBOOT_SBI_CP2AP_WK_MASK;
	ds_det = (cp2ap_status >> CPBOOT_SBI_DS_DET_SHIFT) &
		 CPBOOT_SBI_DS_DET_MASK;
	crash_type = (cp2ap_status >> CPBOOT_SBI_CRASH_TYPE_SHIFT) &
		     CPBOOT_SBI_CRASH_TYPE_MASK;
	rat_mode = (cp2ap_status >> CPBOOT_SBI_RAT_MODE_SHIFT) &
		   CPBOOT_SBI_RAT_MODE_MASK;

	kt_sec = (ap2cp_ktime >> CPBOOT_KTIME_SEC_SHIFT) & CPBOOT_KTIME_SEC_MASK;
	kt_usec = ap2cp_ktime & CPBOOT_KTIME_USEC_MASK;

	return sysfs_emit(buf,
			 "raw ap2cp_msg=%#010x cp2ap_msg=%#010x ap2cp_status=%#010x cp2ap_status=%#010x ap2cp_kerneltime=%#010x\n"
			 "ap ap_status=%u pda_active=%u ap_ds_det=%u ap_uart_noti=%u lcd_status=%u\n"
			 "cp cp_status=%u lte_active=%u cp2ap_wakelock=%u ds_det=%u crash_type=%u rat_mode=%u\n"
			 "ktime sec=%u usec=%u\n",
			 ap2cp_msg, cp2ap_msg, ap2cp_status, cp2ap_status,
			 ap2cp_ktime,
			 ap_status, pda_active, ap_ds_det, ap_uart_noti,
			 lcd_status,
			 cp_status, lte_active, cp2ap_wk, ds_det, crash_type,
			 rat_mode,
			 kt_sec, kt_usec);
}

static void cpboot_zero_io(void __iomem *base, size_t off, size_t len)
{
	size_t i;

	for (i = 0; i < len; i += 4)
		writel(0, base + off + i);
}

static ssize_t shmem_dump_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource res;
	void __iomem *base;
	void __iomem *rx_base = NULL;
	const size_t dump_size = 0x4000;
	const size_t scan_size = 0x1000;
	size_t i, nz_all = 0, nz_srinfo = 0;
	ssize_t first_nz = -1;
	int len = 0;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = cpboot_get_cp_rmem(dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < dump_size)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	base = ioremap_wc(res.start, dump_size);
	if (!base) {
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}
	if (resource_size(&res) >= 0x200040)
		rx_base = ioremap_wc(res.start + 0x200000, 0x40);

	for (i = 0; i < scan_size; i += 4) {
		u32 v = readl(base + i);

		if (v) {
			nz_all++;
			if (first_nz < 0)
				first_nz = i;
			if (i >= 0x28 && i < 0x400)
				nz_srinfo++;
		}
	}

	len += sysfs_emit_at(buf, len,
			     "base=%pa size=%#zx nz_words=%zu/%zu srinfo_nz=%zu first_nz=%zd\n",
			     &res.start, (size_t)resource_size(&res),
			     nz_all, scan_size / 4, nz_srinfo, first_nz);

	len += sysfs_emit_at(buf, len, "hdr[00..24]:");
	for (i = 0x00; i <= 0x24; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "srinfo[28..64]:");
	for (i = 0x28; i <= 0x64; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "mbox[400..424]:");
	for (i = 0x400; i <= 0x424; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	len += sysfs_emit_at(buf, len, "tx[3000..301c]:");
	for (i = 0x3000; i <= 0x301c; i += 4)
		len += sysfs_emit_at(buf, len, " %08x", readl(base + i));
	len += sysfs_emit_at(buf, len, "\n");

	if (rx_base) {
		len += sysfs_emit_at(buf, len, "rx[200000..20001c]:");
		for (i = 0x00; i <= 0x1c; i += 4)
			len += sysfs_emit_at(buf, len, " %08x",
					     readl(rx_base + i));
		len += sysfs_emit_at(buf, len, "\n");
		iounmap(rx_base);
	}

	iounmap(base);
	mutex_unlock(&ctrl->lock);

	return len;
}

static ssize_t shmem_boot_prep_store(struct device *dev,
				     struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource res;
	void __iomem *base, *rx_base;
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	ret = cpboot_get_cp_rmem(dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < 0x201000)
		return -EINVAL;

	mutex_lock(&ctrl->lock);
	if (ctrl->power_state) {
		mutex_unlock(&ctrl->lock);
		return -EBUSY;
	}

	base = ioremap_wc(res.start, 0x4000);
	if (!base) {
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}

	rx_base = ioremap_wc(res.start + 0x200000, 0x100);
	if (!rx_base) {
		iounmap(base);
		mutex_unlock(&ctrl->lock);
		return -ENOMEM;
	}

	cpboot_zero_io(base, 0x0000, 0x0430);
	cpboot_zero_io(base, 0x3000, 0x0100);
	cpboot_zero_io(rx_base, 0x0000, 0x0100);

	if (val == 1) {
		writel(0x424f4f54, base + 0x0000); /* "BOOT" */
		writel(0x00000008, base + 0x3000);
		writel(0x00009100, base + 0x3004);
		wmb();
		writel(0x00000008, base + 0x0018); /* raw_tx_head = 8 */
	}

	wmb();
	iounmap(rx_base);
	iounmap(base);
	mutex_unlock(&ctrl->lock);

	dev_info(dev, "shmem_boot_prep=%u applied (base=%pa)\n", val,
		 &res.start);
	return count;
}

static ssize_t pci_optin_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return sysfs_emit(buf, "%u\n", READ_ONCE(cpboot_pci_optin) ? 1 : 0);
}

static ssize_t pci_optin_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	WRITE_ONCE(cpboot_pci_optin, val != 0);
	dev_info(dev, "pci_optin=%u\n", val);
	return count;
}

static ssize_t s2mpu_grant_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	bool granted;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctrl->lock);
	granted = ctrl->s2mpu_granted;
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf, "%u\n", granted ? 1U : 0U);
}

static int cpboot_hsi2_set_s2mpu(struct device *dev, const struct resource *res,
				 unsigned long perm)
{
	struct arm_smccc_res hvc_res = {};

	mb();
	arm_smccc_hvc(EXYNOS_HVC_SET_S2MPU, EXYNOS_S2MPU_HSI2_ARG1,
		      (unsigned long)res->start,
		      (unsigned long)resource_size(res),
		      perm, 0, 0, 0, &hvc_res);
	mb();

	dev_info(dev,
		 "s2mpu hsi2 region=%s base=%pa size=%#zx perm=%lu ret=%#lx\n",
		 res->name ? res->name : "unknown",
		 &res->start, (size_t)resource_size(res), perm, hvc_res.a0);

	return hvc_res.a0 ? -EIO : 0;
}

static ssize_t s2mpu_grant_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct resource *regions;
	unsigned int val;
	int nreg, i, ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	nreg = of_reserved_mem_region_count(dev->of_node);
	if (nreg < 0)
		return nreg;
	if (!nreg)
		return -ENODEV;

	regions = kcalloc(nreg, sizeof(*regions), GFP_KERNEL);
	if (!regions)
		return -ENOMEM;

	for (i = 0; i < nreg; i++) {
		ret = of_reserved_mem_region_to_resource(dev->of_node, i,
							 &regions[i]);
		if (ret)
			goto out_free;
		if (!resource_size(&regions[i]) ||
		    !IS_ALIGNED(regions[i].start, SZ_64K) ||
		    !IS_ALIGNED(resource_size(&regions[i]), SZ_64K)) {
			ret = -EINVAL;
			goto out_free;
		}
	}

	mutex_lock(&ctrl->lock);
	if (ctrl->s2mpu_granted == !!val) {
		mutex_unlock(&ctrl->lock);
		ret = 0;
		goto out_free;
	}

	if (val) {
		for (i = 0; i < nreg; i++) {
			ret = cpboot_hsi2_set_s2mpu(dev, &regions[i],
						    EXYNOS_S2MPU_READ_WRITE);
			if (ret) {
				while (i-- > 0)
					cpboot_hsi2_set_s2mpu(dev, &regions[i],
							      EXYNOS_S2MPU_NO_ACCESS);
				mutex_unlock(&ctrl->lock);
				goto out_free;
			}
		}
		ctrl->s2mpu_granted = true;
	} else {
		int err = 0;

		for (i = 0; i < nreg; i++) {
			ret = cpboot_hsi2_set_s2mpu(dev, &regions[i],
						    EXYNOS_S2MPU_NO_ACCESS);
			if (ret && !err)
				err = ret;
		}
		if (!err)
			ctrl->s2mpu_granted = false;
		ret = err;
	}
	mutex_unlock(&ctrl->lock);

out_free:
	kfree(regions);
	return ret ? ret : count;
}

struct cpboot_rmem_fh {
	struct cpboot_rmem_dev *rdev;
	atomic64_t seen_msi_seq;
};

static int exynos_cpboot_shmem_open(struct inode *inode, struct file *filp)
{
	struct cpboot_rmem_dev *rdev = container_of(filp->private_data,
						    struct cpboot_rmem_dev,
						    misc);
	struct exynos_cpboot_ctrl *ctrl = rdev->ctrl;
	struct cpboot_rmem_fh *fh;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	fh = kzalloc(sizeof(*fh), GFP_KERNEL);
	if (!fh)
		return -ENOMEM;

	mutex_lock(&ctrl->lock);
	if (!rdev->res_valid) {
		mutex_unlock(&ctrl->lock);
		kfree(fh);
		return -ENODEV;
	}
	if (rdev == &ctrl->rmem[CPBOOT_RMEM_PKTPROC] &&
	    READ_ONCE(ctrl->pktproc.enabled)) {
		mutex_unlock(&ctrl->lock);
		kfree(fh);
		return -EBUSY;
	}
	if (!rdev->base) {
		rdev->base = ioremap_wc(rdev->res.start,
					resource_size(&rdev->res));
		if (!rdev->base) {
			mutex_unlock(&ctrl->lock);
			kfree(fh);
			return -ENOMEM;
		}
	}
	rdev->open_cnt++;
	fh->rdev = rdev;
	atomic64_set(&fh->seen_msi_seq, atomic64_read(&ctrl->msi_seq));
	filp->private_data = fh;
	mutex_unlock(&ctrl->lock);

	return 0;
}

static int exynos_cpboot_shmem_release(struct inode *inode, struct file *filp)
{
	struct cpboot_rmem_fh *fh = filp->private_data;
	struct cpboot_rmem_dev *rdev = fh->rdev;
	struct exynos_cpboot_ctrl *ctrl = rdev->ctrl;

	mutex_lock(&ctrl->lock);
	if (rdev->open_cnt > 0)
		rdev->open_cnt--;
	if (!rdev->open_cnt && rdev->base) {
		iounmap(rdev->base);
		rdev->base = NULL;
	}
	mutex_unlock(&ctrl->lock);
	kfree(fh);

	return 0;
}

static loff_t exynos_cpboot_shmem_llseek(struct file *filp, loff_t offset,
					 int whence)
{
	struct cpboot_rmem_fh *fh = filp->private_data;
	struct cpboot_rmem_dev *rdev = fh->rdev;

	if (!rdev->res_valid)
		return -ENODEV;

	return fixed_size_llseek(filp, offset, whence,
				 resource_size(&rdev->res));
}

static int cpboot_shmem_prepare_xfer(struct file *filp, size_t count, loff_t pos,
				     bool is_write,
				     struct cpboot_rmem_dev **rdev_out,
				     size_t *len_out)
{
	struct cpboot_rmem_fh *fh = filp->private_data;
	struct cpboot_rmem_dev *rdev = fh->rdev;
	resource_size_t size;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!rdev->res_valid)
		return -ENODEV;
	if (pos < 0)
		return -EINVAL;

	size = resource_size(&rdev->res);
	if (pos >= size)
		return is_write ? -ENOSPC : 0;

	*rdev_out = rdev;
	*len_out = min_t(size_t, count, min_t(u64, size - pos, SZ_2M));
	return 1;
}

static ssize_t exynos_cpboot_shmem_read(struct file *filp, char __user *ubuf,
					size_t count, loff_t *ppos)
{
	struct cpboot_rmem_fh *fh = filp->private_data;
	struct cpboot_rmem_dev *rdev;
	size_t len;
	void *kbuf;
	s64 seq;
	int ret;

	ret = cpboot_shmem_prepare_xfer(filp, count, *ppos, false, &rdev, &len);
	if (ret <= 0)
		return ret;
	if (!len)
		return 0;

	kbuf = kvmalloc(len, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	/*
	 * Snapshot msi_seq before copying I/O so an MSI arriving during
	 * memcpy_fromio remains visible on the next poll().
	 */
	seq = atomic64_read(&rdev->ctrl->msi_seq);
	smp_rmb();

	mutex_lock(&rdev->ctrl->lock);
	if (!rdev->base) {
		mutex_unlock(&rdev->ctrl->lock);
		kvfree(kbuf);
		return -ENODEV;
	}
	rmb();
	memcpy_fromio(kbuf, rdev->base + *ppos, len);
	mutex_unlock(&rdev->ctrl->lock);

	atomic64_set(&fh->seen_msi_seq, seq);

	if (copy_to_user(ubuf, kbuf, len)) {
		kvfree(kbuf);
		return -EFAULT;
	}

	kvfree(kbuf);
	*ppos += len;
	return len;
}

static ssize_t exynos_cpboot_shmem_write(struct file *filp,
					 const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	struct cpboot_rmem_dev *rdev;
	size_t len;
	void *kbuf;
	int ret;

	ret = cpboot_shmem_prepare_xfer(filp, count, *ppos, true, &rdev, &len);
	if (ret <= 0)
		return ret;
	if (!len)
		return 0;

	kbuf = kvmalloc(len, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	if (copy_from_user(kbuf, ubuf, len)) {
		kvfree(kbuf);
		return -EFAULT;
	}

	mutex_lock(&rdev->ctrl->lock);
	if (!rdev->base) {
		mutex_unlock(&rdev->ctrl->lock);
		kvfree(kbuf);
		return -ENODEV;
	}
	memcpy_toio(rdev->base + *ppos, kbuf, len);
	wmb();
	mutex_unlock(&rdev->ctrl->lock);

	kvfree(kbuf);
	*ppos += len;
	return len;
}

static __poll_t exynos_cpboot_shmem_poll(struct file *filp, poll_table *wait)
{
	struct cpboot_rmem_fh *fh = filp->private_data;
	struct cpboot_rmem_dev *rdev = fh->rdev;
	struct exynos_cpboot_ctrl *ctrl = rdev->ctrl;
	__poll_t mask = EPOLLOUT | EPOLLWRNORM;

	if (!capable(CAP_SYS_ADMIN))
		return EPOLLERR;
	if (!rdev->res_valid)
		return EPOLLERR | EPOLLHUP;

	poll_wait(filp, &ctrl->msi_wq, wait);

	if (atomic64_read(&ctrl->msi_seq) != atomic64_read(&fh->seen_msi_seq))
		mask |= EPOLLIN | EPOLLRDNORM;

	return mask;
}

static const struct file_operations exynos_cpboot_shmem_fops = {
	.owner = THIS_MODULE,
	.open = exynos_cpboot_shmem_open,
	.release = exynos_cpboot_shmem_release,
	.llseek = exynos_cpboot_shmem_llseek,
	.read = exynos_cpboot_shmem_read,
	.write = exynos_cpboot_shmem_write,
	.poll = exynos_cpboot_shmem_poll,
};

static int cpboot_get_cp_rmem(struct device *dev, struct resource *res);
static void cpboot_zero_io(void __iomem *base, size_t off, size_t len);

static inline u32 cpboot_sbd_rp_off(unsigned int array_idx, unsigned int ch_idx)
{
	return CPBOOT_SBD_RP_OFF + (array_idx * CPBOOT_SBD_NUM_CH + ch_idx) * 2;
}

static void cpboot_sbd_flush_rx(struct cpboot_sbd_ch *ch)
{
	struct cpboot_sbd_pkt *pkt, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&ch->q_lock, flags);
	list_for_each_entry_safe(pkt, tmp, &ch->rx_list, node) {
		list_del(&pkt->node);
		kfree(pkt);
	}
	ch->rx_qlen = 0;
	spin_unlock_irqrestore(&ch->q_lock, flags);
}

static void cpboot_sbd_init_dir(void __iomem *base, u16 ch_id, u16 slots,
				u16 buf_size, u32 attr_off, u32 buf_off,
				u32 data_off)
{
	unsigned int j;

	cpboot_zero_io(base, attr_off, 0x20);
	writew(ch_id, base + attr_off + 0x00);
	writew(slots, base + attr_off + 0x0c);
	writew(buf_size, base + attr_off + 0x10);

	for (j = 0; j < slots; j++) {
		writel(data_off + j * buf_size, base + buf_off + j * 4);
		writel(0, base + buf_off + slots * 4 + j * 4);
	}
}

static void cpboot_sbd_write_tables(struct cpboot_sbd *sbd)
{
	unsigned int i;

	cpboot_zero_io(sbd->base, CPBOOT_SBD_HDR_OFF,
		       CPBOOT_SBD_HDR_END - CPBOOT_SBD_HDR_OFF);
	writel(0xaa, sbd->base + 0x0000);
	writel(1, sbd->base + CPBOOT_SBD_HDR_OFF + 0x00);
	writel(CPBOOT_SBD_NUM_CH, sbd->base + CPBOOT_SBD_HDR_OFF + 0x04);
	writel(CPBOOT_SBD_RP_OFF, sbd->base + CPBOOT_SBD_HDR_OFF + 0x08);

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		struct cpboot_sbd_ch *ch = &sbd->ch[i];
		const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
		u32 desc_off = CPBOOT_SBD_HDR_OFF + 0x0c + i * 16;

		writel(ch->ul_attr_off, sbd->base + desc_off + 0x00);
		writel(ch->ul_buf_off, sbd->base + desc_off + 0x04);
		writel(ch->dl_attr_off, sbd->base + desc_off + 0x08);
		writel(ch->dl_buf_off, sbd->base + desc_off + 0x0c);

		cpboot_sbd_init_dir(sbd->base, cfg->ch_id, cfg->ul_slots,
				    cfg->buf_size, ch->ul_attr_off,
				    ch->ul_buf_off, ch->ul_data_off);
		cpboot_sbd_init_dir(sbd->base, cfg->ch_id, cfg->dl_slots,
				    cfg->buf_size, ch->dl_attr_off,
				    ch->dl_buf_off, ch->dl_data_off);

		cpboot_zero_io(sbd->base, ch->ul_data_off,
			       (size_t)cfg->ul_slots * cfg->buf_size);
		ch->dl_tail_shadow = 0;
		ch->ul_head_shadow = 0;
		ch->rx_frames = 0;
		ch->tx_frames = 0;
		ch->rx_drops = 0;
	}
	wmb();
}

static struct cpboot_sbd_ch *cpboot_sbd_find_netdev_ch(struct cpboot_sbd *sbd,
						       u16 ch_id)
{
	unsigned int i;

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		struct cpboot_sbd_ch *ch = &sbd->ch[i];

		if (ch->cfg->is_netdev && ch->cfg->ch_id == ch_id)
			return ch;
	}
	return NULL;
}

static void cpboot_sbd_rx_netdev_buf(struct cpboot_sbd_ch *ch,
				     void __iomem *buf, u16 pkt_len)
{
	struct net_device *netdev = READ_ONCE(ch->netdev);
	struct sk_buff *skb;
	__be16 proto;
	u8 ver;

	if (!netdev || netdev->reg_state != NETREG_REGISTERED ||
	    !netif_running(netdev)) {
		ch->rx_drops++;
		return;
	}

	skb = netdev_alloc_skb_ip_align(netdev, pkt_len);
	if (!skb) {
		netdev->stats.rx_dropped++;
		ch->rx_drops++;
		return;
	}

	rmb();
	memcpy_fromio(skb_put(skb, pkt_len), buf, pkt_len);

	ver = skb->data[0] >> 4;
	if (ver == 4) {
		proto = htons(ETH_P_IP);
	} else if (ver == 6) {
		proto = htons(ETH_P_IPV6);
	} else {
		dev_kfree_skb_any(skb);
		netdev->stats.rx_dropped++;
		ch->rx_drops++;
		return;
	}

	skb->protocol = proto;
	skb->dev = netdev;
	skb_reset_mac_header(skb);
	netif_rx(skb);

	netdev->stats.rx_packets++;
	netdev->stats.rx_bytes += pkt_len;
	ch->rx_frames++;
}

static void cpboot_sbd_rx_work(struct work_struct *work)
{
	struct cpboot_sbd *sbd = container_of(work, struct cpboot_sbd, rx_work);
	unsigned int i;

	mutex_lock(&sbd->rx_lock);
	if (!READ_ONCE(sbd->enabled) || !sbd->base) {
		mutex_unlock(&sbd->rx_lock);
		return;
	}

	rmb();
	if (readl(sbd->base + 0x0000) != 0xaa ||
	    readl(sbd->base + CPBOOT_SBD_HDR_OFF) != 1) {
		mutex_unlock(&sbd->rx_lock);
		return;
	}

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		struct cpboot_sbd_ch *ch = &sbd->ch[i];
		const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
		u16 cur = ch->dl_tail_shadow;
		u16 dl_head = readw(sbd->base + cpboot_sbd_rp_off(3, i));
		u16 ul_tail = readw(sbd->base + cpboot_sbd_rp_off(0, i));
		u16 ul_head = readw(sbd->base + cpboot_sbd_rp_off(1, i));
		unsigned int drained = 0;

		if (dl_head >= cfg->dl_slots) {
			dev_warn_ratelimited(sbd->ctrl->dev,
					     "SBD ch=%u invalid dl_head=%u\n",
					     cfg->ch_id, dl_head);
			continue;
		}

		while (cur != dl_head && drained < cfg->dl_slots) {
			u32 len_off = ch->dl_buf_off + cfg->dl_slots * 4 + cur * 4;
			u32 raw_len = readl(sbd->base + len_off);
			u16 pkt_len = raw_len & 0xffff;

			if (pkt_len > 0 && pkt_len <= cfg->buf_size) {
				struct cpboot_sbd_ch *net_ch = NULL;
				void __iomem *slot_buf = sbd->base +
					ch->dl_data_off + cur * cfg->buf_size;

				if (cfg->is_netdev) {
					net_ch = ch;
				} else if (cfg->ch_id == 0) {
					u16 sub_ch = (raw_len >> 16) & 0xffff;

					net_ch = cpboot_sbd_find_netdev_ch(sbd,
									   sub_ch);
				}

				if (net_ch) {
					cpboot_sbd_rx_netdev_buf(net_ch,
								 slot_buf,
								 pkt_len);
				} else {
					struct cpboot_sbd_pkt *pkt;
					unsigned long flags;
					bool dropped = false;

					pkt = kmalloc(sizeof(*pkt) + pkt_len,
						      GFP_KERNEL);
					if (!pkt) {
						ch->rx_drops++;
					} else {
						pkt->len = pkt_len;
						rmb();
						memcpy_fromio(pkt->data,
							      slot_buf,
							      pkt_len);

						spin_lock_irqsave(&ch->q_lock, flags);
						if (ch->rx_qlen >= CPBOOT_SBD_RX_QUEUE_MAX) {
							dropped = true;
							ch->rx_drops++;
						} else {
							list_add_tail(&pkt->node,
								      &ch->rx_list);
							ch->rx_qlen++;
							ch->rx_frames++;
						}
						spin_unlock_irqrestore(&ch->q_lock, flags);
						if (dropped)
							kfree(pkt);
					}
				}
			} else {
				ch->rx_drops++;
			}

			cur = (cur + 1) % cfg->dl_slots;
			drained++;
		}

		if (cur != ch->dl_tail_shadow) {
			ch->dl_tail_shadow = cur;
			wmb();
			writew(cur, sbd->base + cpboot_sbd_rp_off(2, i));
			wmb();
			if (!cfg->is_netdev)
				wake_up_interruptible_all(&ch->rx_wq);
		}

		if (((ul_head + 1) % cfg->ul_slots) != ul_tail) {
			if (cfg->is_netdev) {
				struct net_device *netdev = READ_ONCE(ch->netdev);

				if (netdev &&
				    netdev->reg_state == NETREG_REGISTERED &&
				    netif_queue_stopped(netdev))
					netif_wake_queue(netdev);
			} else {
				wake_up_interruptible_all(&ch->ul_wq);
			}
		}
	}

	mutex_unlock(&sbd->rx_lock);
}

static bool cpboot_sbd_ul_has_space(struct cpboot_sbd_ch *ch)
{
	struct cpboot_sbd *sbd = ch->sbd;
	const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
	u16 ul_tail, ul_head;

	if (!READ_ONCE(sbd->enabled) || !sbd->base)
		return false;

	rmb();
	ul_tail = readw(sbd->base + cpboot_sbd_rp_off(0, ch->idx));
	ul_head = readw(sbd->base + cpboot_sbd_rp_off(1, ch->idx));
	return ((ul_head + 1) % cfg->ul_slots) != ul_tail;
}

/* Caller must hold sbd->tx_lock with interrupts disabled. */
static int cpboot_sbd_tx_locked(struct cpboot_sbd_ch *ch, const void *data,
				size_t len, bool *ring_full)
{
	struct cpboot_sbd *sbd = ch->sbd;
	const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
	u16 ul_tail, ul_head, next_head;
	u32 len_off, raw_len;
	int ret;

	if (!READ_ONCE(sbd->enabled) || !sbd->base)
		return -ENODEV;

	rmb();
	ul_tail = readw(sbd->base + cpboot_sbd_rp_off(0, ch->idx));
	ul_head = readw(sbd->base + cpboot_sbd_rp_off(1, ch->idx));
	if (ul_head >= cfg->ul_slots)
		return -EIO;

	next_head = (ul_head + 1) % cfg->ul_slots;
	if (next_head == ul_tail) {
		if (ring_full)
			*ring_full = true;
		return -ENOSPC;
	}

	len_off = ch->ul_buf_off + cfg->ul_slots * 4 + ul_head * 4;
	/* MAIN ch=10..19 reads channel ID from raw_len >> 16 */
	raw_len = cfg->is_netdev ? (((u32)cfg->ch_id << 16) | len) : len;

	memcpy_toio(sbd->base + ch->ul_data_off + ul_head * cfg->buf_size,
		    data, len);
	writel(raw_len, sbd->base + len_off);
	wmb();
	writew(next_head, sbd->base + cpboot_sbd_rp_off(1, ch->idx));
	ch->ul_head_shadow = next_head;
	cpboot_write_kerneltime_io(sbd->base);
	writel(0x80, sbd->base + CPBOOT_MBOX_AP2CP_MSG);
	wmb();

	ret = cpboot_sbd_ring_doorbell(CPBOOT_DB_AP2CP_MSG);
	if (!ret)
		ch->tx_frames++;
	if (ring_full)
		*ring_full = (((next_head + 1) % cfg->ul_slots) == ul_tail);
	return ret;
}

static int cpboot_rmnet_open(struct net_device *dev)
{
	netif_start_queue(dev);
	return 0;
}

static int cpboot_rmnet_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	return 0;
}

static netdev_tx_t cpboot_rmnet_xmit(struct sk_buff *skb,
				     struct net_device *dev)
{
	struct cpboot_rmnet_priv *priv = netdev_priv(dev);
	struct cpboot_sbd_ch *ch = priv->ch;
	struct cpboot_sbd *sbd = ch->sbd;
	const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
	bool ring_full = false;
	unsigned long flags;
	int ret;

	if (!skb->len || skb->len > cfg->buf_size || skb_linearize(skb)) {
		dev->stats.tx_dropped++;
		dev_kfree_skb_any(skb);
		return NETDEV_TX_OK;
	}

	spin_lock_irqsave(&sbd->tx_lock, flags);
	ret = cpboot_sbd_tx_locked(ch, skb->data, skb->len, &ring_full);
	if (ret == -ENOSPC) {
		netif_stop_queue(dev);
		spin_unlock_irqrestore(&sbd->tx_lock, flags);
		return NETDEV_TX_BUSY;
	}
	if (!ret) {
		dev->stats.tx_packets++;
		dev->stats.tx_bytes += skb->len;
	} else if (ret == -ENODEV) {
		dev->stats.tx_dropped++;
	} else {
		dev->stats.tx_errors++;
	}
	if (ring_full)
		netif_stop_queue(dev);
	spin_unlock_irqrestore(&sbd->tx_lock, flags);

	dev_kfree_skb_any(skb);
	return NETDEV_TX_OK;
}

static const struct net_device_ops cpboot_rmnet_ops = {
	.ndo_open = cpboot_rmnet_open,
	.ndo_stop = cpboot_rmnet_stop,
	.ndo_start_xmit = cpboot_rmnet_xmit,
};

static void cpboot_rmnet_setup(struct net_device *dev)
{
	dev->netdev_ops = &cpboot_rmnet_ops;
	dev->type = ARPHRD_RAWIP;
	dev->flags = IFF_POINTOPOINT | IFF_NOARP;
	dev->hard_header_len = 0;
	dev->addr_len = 0;
	dev->mtu = 1500;
	dev->min_mtu = 68;
	dev->max_mtu = 2044;
	dev->tx_queue_len = 1000;
	dev->needs_free_netdev = false;
}

static void cpboot_sbd_cleanup_state(struct cpboot_sbd *sbd,
				     struct net_device *unreg_devs[CPBOOT_SBD_NUM_CH])
{
	unsigned long flags;
	unsigned int i;

	cancel_work_sync(&sbd->rx_work);

	/* Unregister netdevs outside locks (RTNL safety) before unmapping base */
	if (unreg_devs) {
		for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
			if (!unreg_devs[i])
				continue;
			unregister_netdev(unreg_devs[i]);
			free_netdev(unreg_devs[i]);
		}
	}

	mutex_lock(&sbd->ctrl_lock);
	spin_lock_irqsave(&sbd->tx_lock, flags);
	mutex_lock(&sbd->rx_lock);
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		WRITE_ONCE(sbd->ch[i].netdev, NULL);
		cpboot_sbd_flush_rx(&sbd->ch[i]);
	}
	if (!sbd->open_cnt && sbd->base) {
		iounmap(sbd->base);
		sbd->base = NULL;
	}
	mutex_unlock(&sbd->rx_lock);
	spin_unlock_irqrestore(&sbd->tx_lock, flags);
	mutex_unlock(&sbd->ctrl_lock);
}

static void cpboot_sbd_disable(struct exynos_cpboot_ctrl *ctrl)
{
	struct cpboot_sbd *sbd = &ctrl->sbd;
	struct net_device *unreg_devs[CPBOOT_SBD_NUM_CH] = { };
	unsigned int i;

	mutex_lock(&sbd->enable_lock);
	mutex_lock(&sbd->ctrl_lock);
	if (!sbd->enabled) {
		mutex_unlock(&sbd->ctrl_lock);
		mutex_unlock(&sbd->enable_lock);
		return;
	}
	WRITE_ONCE(sbd->enabled, false);
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		unreg_devs[i] = sbd->ch[i].netdev;
		WRITE_ONCE(sbd->ch[i].netdev, NULL);
		wake_up_interruptible_all(&sbd->ch[i].rx_wq);
		wake_up_interruptible_all(&sbd->ch[i].ul_wq);
	}
	smp_wmb();
	mutex_unlock(&sbd->ctrl_lock);

	cpboot_sbd_cleanup_state(sbd, unreg_devs);
	mutex_unlock(&sbd->enable_lock);

	dev_info(ctrl->dev, "SBD disabled\n");
}

static int cpboot_sbd_enable(struct exynos_cpboot_ctrl *ctrl)
{
	struct cpboot_sbd *sbd = &ctrl->sbd;
	struct net_device *netdevs[CPBOOT_SBD_NUM_CH] = { };
	struct resource res;
	unsigned long flags;
	unsigned int i, j, netdev_cnt = 0;
	int ret;

	ret = cpboot_get_cp_rmem(ctrl->dev, &res);
	if (ret)
		return ret;
	if (resource_size(&res) < CPBOOT_SBD_MIN_SHMEM_SIZE)
		return -EINVAL;

	mutex_lock(&sbd->enable_lock);
	mutex_lock(&sbd->ctrl_lock);
	if (sbd->enabled) {
		mutex_unlock(&sbd->ctrl_lock);
		mutex_unlock(&sbd->enable_lock);
		return 0;
	}
	if (sbd->open_cnt) {
		mutex_unlock(&sbd->ctrl_lock);
		mutex_unlock(&sbd->enable_lock);
		return -EBUSY;
	}
	mutex_unlock(&sbd->ctrl_lock);

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		const struct cpboot_sbd_ch_cfg *cfg = sbd->ch[i].cfg;
		struct cpboot_rmnet_priv *priv;

		if (!cfg->is_netdev)
			continue;
		netdevs[i] = alloc_netdev(sizeof(*priv), cfg->dev_name,
					  NET_NAME_ENUM, cpboot_rmnet_setup);
		if (!netdevs[i]) {
			ret = -ENOMEM;
			goto err_free_netdevs;
		}
		priv = netdev_priv(netdevs[i]);
		priv->ch = &sbd->ch[i];
		SET_NETDEV_DEV(netdevs[i], ctrl->dev);
		netdev_cnt++;
	}

	mutex_lock(&sbd->ctrl_lock);
	if (!sbd->base) {
		sbd->base = ioremap_wc(res.start, resource_size(&res));
		if (!sbd->base) {
			mutex_unlock(&sbd->ctrl_lock);
			ret = -ENOMEM;
			goto err_free_netdevs;
		}
		sbd->size = resource_size(&res);
	}

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++)
		cpboot_sbd_flush_rx(&sbd->ch[i]);
	cpboot_sbd_write_tables(sbd);

	spin_lock_irqsave(&sbd->tx_lock, flags);
	mutex_lock(&sbd->rx_lock);
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++)
		WRITE_ONCE(sbd->ch[i].netdev, netdevs[i]);
	WRITE_ONCE(sbd->enabled, true);
	smp_wmb();
	mutex_unlock(&sbd->rx_lock);
	spin_unlock_irqrestore(&sbd->tx_lock, flags);
	mutex_unlock(&sbd->ctrl_lock);

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		if (!netdevs[i])
			continue;
		ret = register_netdev(netdevs[i]);
		if (ret)
			goto err_unreg_netdevs;
	}

	mutex_unlock(&sbd->enable_lock);

	dev_info(ctrl->dev,
		 "SBD enabled (base=%pa, %u channels, %u rmnet netdevs registered)\n",
		 &res.start, CPBOOT_SBD_NUM_CH, netdev_cnt);
	return 0;

err_unreg_netdevs:
	for (j = 0; j < i; j++) {
		if (netdevs[j])
			unregister_netdev(netdevs[j]);
	}
	mutex_lock(&sbd->ctrl_lock);
	WRITE_ONCE(sbd->enabled, false);
	smp_wmb();
	mutex_unlock(&sbd->ctrl_lock);
	cpboot_sbd_cleanup_state(sbd, NULL);
err_free_netdevs:
	for (j = 0; j < CPBOOT_SBD_NUM_CH; j++) {
		if (netdevs[j])
			free_netdev(netdevs[j]);
	}
	mutex_unlock(&sbd->enable_lock);
	return ret;
}

static ssize_t sbd_enable_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return sysfs_emit(buf, "%u\n", READ_ONCE(ctrl->sbd.enabled) ? 1U : 0U);
}

static ssize_t sbd_enable_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	if (val)
		ret = cpboot_sbd_enable(ctrl);
	else
		cpboot_sbd_disable(ctrl);

	return ret ? ret : count;
}

static ssize_t sbd_status_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct cpboot_sbd *sbd = &ctrl->sbd;
	int len = 0;
	unsigned int i;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&sbd->ctrl_lock);
	len += sysfs_emit_at(buf, len, "enabled=%u open_cnt=%u\n",
			     sbd->enabled ? 1U : 0U, sbd->open_cnt);
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		struct cpboot_sbd_ch *ch = &sbd->ch[i];
		const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
		u16 ul_t = 0, ul_h = 0, dl_t = 0, dl_h = 0;
		unsigned long flags;
		unsigned int qlen;

		if (sbd->enabled && sbd->base) {
			rmb();
			ul_t = readw(sbd->base + cpboot_sbd_rp_off(0, i));
			ul_h = readw(sbd->base + cpboot_sbd_rp_off(1, i));
			dl_t = readw(sbd->base + cpboot_sbd_rp_off(2, i));
			dl_h = readw(sbd->base + cpboot_sbd_rp_off(3, i));
		}
		spin_lock_irqsave(&ch->q_lock, flags);
		qlen = ch->rx_qlen;
		spin_unlock_irqrestore(&ch->q_lock, flags);

		len += sysfs_emit_at(buf, len,
				     "%s(ch=%u): rp=(%u,%u,%u,%u) rx=%llu tx=%llu drops=%llu qlen=%u\n",
				     cfg->dev_name, cfg->ch_id,
				     ul_t, ul_h, dl_t, dl_h,
				     ch->rx_frames, ch->tx_frames,
				     ch->rx_drops, qlen);
	}
	mutex_unlock(&sbd->ctrl_lock);

	return len;
}

static void cpboot_pktproc_rx_work(struct work_struct *work)
{
	struct cpboot_pktproc *pp = container_of(work, struct cpboot_pktproc,
						 rx_work);
	u32 fore, rear;
	unsigned int drained = 0;

	mutex_lock(&pp->lock);
	if (!READ_ONCE(pp->enabled) || !pp->base) {
		mutex_unlock(&pp->lock);
		return;
	}

	rmb();
	/*
	 * Shannon MAIN DMA maps +0x10 as AP->CP limit (avail = (+0x10 - +0x14)
	 * mod num_desc) and +0x14 as CP->AP producer head.
	 */
	fore = readl(pp->base + 0x14);
	rear = pp->ap_rear;
	if (fore >= CPBOOT_PKTPROC_NUM_DESC ||
	    rear >= CPBOOT_PKTPROC_NUM_DESC) {
		dev_warn_ratelimited(pp->ctrl->dev,
				     "PktProc invalid ptrs fore=%u rear=%u\n",
				     fore, rear);
		mutex_unlock(&pp->lock);
		return;
	}

	while (rear != fore && drained < CPBOOT_PKTPROC_NUM_DESC) {
		u32 off = CPBOOT_PKTPROC_DESC_OFF +
			  rear * CPBOOT_PKTPROC_DESC_SIZE;
		u32 w0 = readl(pp->base + off + 0x00);
		u32 w1 = readl(pp->base + off + 0x04);
		u32 w2 = readl(pp->base + off + 0x08);
		u32 w3 = readl(pp->base + off + 0x0c);

		dev_info_ratelimited(pp->ctrl->dev,
				     "PktProc DL desc[%u]: %#010x %#010x %#010x %#010x\n",
				     rear, w0, w1, w2, w3);
		pp->rx_drops++;
		cpboot_pktproc_fill_sktbuf(pp->base, rear);
		rear = (rear + 1) % CPBOOT_PKTPROC_NUM_DESC;
		drained++;
	}

	if (drained) {
		pp->ap_rear = rear;
		wmb();
		writel((rear + CPBOOT_PKTPROC_NUM_DESC - 1) %
		       CPBOOT_PKTPROC_NUM_DESC, pp->base + 0x10);
		wmb();
	}
	mutex_unlock(&pp->lock);
}

static int cpboot_pktproc_enable(struct exynos_cpboot_ctrl *ctrl)
{
	struct cpboot_rmem_dev *rdev = &ctrl->rmem[CPBOOT_RMEM_PKTPROC];
	struct cpboot_pktproc *pp = &ctrl->pktproc;
	int ret = 0;

	mutex_lock(&ctrl->lock);
	if (!rdev->res_valid) {
		ret = -ENODEV;
		goto out_ctrl;
	}
	if (resource_size(&rdev->res) < CPBOOT_PKTPROC_MIN_BYTES) {
		ret = -EINVAL;
		goto out_ctrl;
	}
	if (rdev->open_cnt) {
		ret = -EBUSY;
		goto out_ctrl;
	}

	mutex_lock(&pp->lock);
	if (pp->enabled) {
		mutex_unlock(&pp->lock);
		goto out_ctrl;
	}

	pp->base = ioremap_wc(rdev->res.start, resource_size(&rdev->res));
	if (!pp->base) {
		mutex_unlock(&pp->lock);
		ret = -ENOMEM;
		goto out_ctrl;
	}
	pp->size = resource_size(&rdev->res);

	cpboot_zero_io(pp->base, 0, CPBOOT_PKTPROC_INIT_BYTES);
	for (u32 i = 0; i < CPBOOT_PKTPROC_NUM_DESC; i++)
		cpboot_pktproc_fill_sktbuf(pp->base, i);
	writel(CPBOOT_PKTPROC_INFO, pp->base + 0x00);
	writel(CPBOOT_PKTPROC_CP_BASE + CPBOOT_PKTPROC_DESC_OFF,
	       pp->base + 0x04);
	writel(CPBOOT_PKTPROC_NUM_DESC, pp->base + 0x08);
	writel(CPBOOT_PKTPROC_CP_BASE + CPBOOT_PKTPROC_DATA_OFF,
	       pp->base + 0x0c);
	writel(CPBOOT_PKTPROC_NUM_DESC - 1, pp->base + 0x10);
	writel(0, pp->base + 0x14);
	pp->ap_rear = 0;
	wmb();

	pp->rx_pkts = 0;
	pp->rx_drops = 0;
	WRITE_ONCE(pp->enabled, true);
	smp_wmb();
	mutex_unlock(&pp->lock);
	mutex_unlock(&ctrl->lock);

	dev_info(ctrl->dev,
		 "PktProc v2 enabled (base=%pa size=%#zx desc_base=%#x num_desc=%u)\n",
		 &rdev->res.start, (size_t)pp->size,
		 CPBOOT_PKTPROC_CP_BASE + CPBOOT_PKTPROC_DESC_OFF,
		 CPBOOT_PKTPROC_NUM_DESC);
	return 0;

out_ctrl:
	mutex_unlock(&ctrl->lock);
	return ret;
}

static void cpboot_pktproc_disable(struct exynos_cpboot_ctrl *ctrl)
{
	struct cpboot_pktproc *pp = &ctrl->pktproc;
	bool was_enabled;

	mutex_lock(&pp->lock);
	was_enabled = pp->enabled;
	WRITE_ONCE(pp->enabled, false);
	smp_wmb();
	mutex_unlock(&pp->lock);

	cancel_work_sync(&pp->rx_work);

	mutex_lock(&pp->lock);
	if (pp->base) {
		iounmap(pp->base);
		pp->base = NULL;
	}
	pp->size = 0;
	mutex_unlock(&pp->lock);

	if (was_enabled)
		dev_info(ctrl->dev, "PktProc v2 disabled\n");
}

static ssize_t pktproc_enable_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	return sysfs_emit(buf, "%u\n", READ_ONCE(ctrl->pktproc.enabled) ? 1U : 0U);
}

static ssize_t pktproc_enable_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	unsigned int val;
	int ret = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	ret = kstrtouint(buf, 10, &val);
	if (ret)
		return ret;
	if (val > 1)
		return -EINVAL;

	if (val)
		ret = cpboot_pktproc_enable(ctrl);
	else
		cpboot_pktproc_disable(ctrl);

	return ret ? ret : count;
}

static ssize_t pktproc_status_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct cpboot_pktproc *pp = &ctrl->pktproc;
	u32 info = 0, desc_base = 0, buff_base = 0, num_desc = 0;
	u32 fore = 0, rear = 0, ap_limit = 0;
	bool enabled;
	u64 rx_pkts, rx_drops;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&pp->lock);
	enabled = pp->enabled;
	rx_pkts = pp->rx_pkts;
	rx_drops = pp->rx_drops;
	rear = pp->ap_rear;
	if (enabled && pp->base) {
		rmb();
		info = readl(pp->base + 0x00);
		desc_base = readl(pp->base + 0x04);
		num_desc = readl(pp->base + 0x08);
		buff_base = readl(pp->base + 0x0c);
		ap_limit = readl(pp->base + 0x10);
		fore = readl(pp->base + 0x14);
	}
	mutex_unlock(&pp->lock);

	return sysfs_emit(buf,
			 "enabled=%u info=%#x desc_base=%#x buff_base=%#x num_desc=%u fore=%u rear=%u ap_limit=%u rx_pkts=%llu rx_drops=%llu\n",
			 enabled ? 1U : 0U, info, desc_base, buff_base, num_desc,
			 fore, rear, ap_limit, rx_pkts, rx_drops);
}

static ssize_t cp_events_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct exynos_cpboot_ctrl *ctrl = dev_get_drvdata(dev);
	struct cpboot_event_irq *ps = &ctrl->evt_irqs[CPBOOT_EVT_CP_PS_HOLD];
	struct cpboot_event_irq *pa = &ctrl->evt_irqs[CPBOOT_EVT_PHONE_ACTIVE];
	struct cpboot_event_irq *cw = &ctrl->evt_irqs[CPBOOT_EVT_CP2AP_WAKE];
	bool active;
	int ps_irq, pa_irq, cw_irq;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&ctrl->lock);
	active = ps->requested || pa->requested || cw->requested;
	ps_irq = ps->irq;
	pa_irq = pa->irq;
	cw_irq = cw->irq;
	mutex_unlock(&ctrl->lock);

	return sysfs_emit(buf,
			  "irqs_active=%u cp_ps_hold_irq=%d cp_ps_hold_total=%d cp_ps_hold_rise=%d cp_ps_hold_fall=%d cp_ps_hold_storm=%d phone_active_irq=%d phone_active_total=%d phone_active_rise=%d phone_active_fall=%d phone_active_storm=%d cp2ap_wake_irq=%d cp2ap_wake_total=%d cp2ap_wake_rise=%d cp2ap_wake_fall=%d cp2ap_wake_storm=%d\n",
			  active ? 1U : 0U,
			  ps_irq,
			  atomic_read(&ps->total),
			  atomic_read(&ps->rise),
			  atomic_read(&ps->fall),
			  atomic_read(&ps->storm_disabled),
			  pa_irq,
			  atomic_read(&pa->total),
			  atomic_read(&pa->rise),
			  atomic_read(&pa->fall),
			  atomic_read(&pa->storm_disabled),
			  cw_irq,
			  atomic_read(&cw->total),
			  atomic_read(&cw->rise),
			  atomic_read(&cw->fall),
			  atomic_read(&cw->storm_disabled));
}

static DEVICE_ATTR(status, 0400, status_show, NULL);
static DEVICE_ATTR(cp_power, 0600, cp_power_show, cp_power_store);
static DEVICE_ATTR(ap2cp_wake, 0600, ap2cp_wake_show, ap2cp_wake_store);
static DEVICE_ATTR(pcie_link_ack, 0200, NULL, pcie_link_ack_store);
static DEVICE_ATTR(pda_active, 0600, pda_active_show, pda_active_store);
static DEVICE_ATTR(ap_status, 0600, ap_status_show, ap_status_store);
static DEVICE_ATTR(lcd_status, 0600, lcd_status_show, lcd_status_store);
static DEVICE_ATTR(ds_det, 0600, ds_det_show, ds_det_store);
static DEVICE_ATTR(uart_noti, 0600, uart_noti_show, uart_noti_store);
static DEVICE_ATTR(ap2cp_msg, 0600, ap2cp_msg_show, ap2cp_msg_store);
static DEVICE_ATTR(cp_mbox, 0400, cp_mbox_show, NULL);
static DEVICE_ATTR(cp_events, 0400, cp_events_show, NULL);
static DEVICE_ATTR(shmem_dump, 0400, shmem_dump_show, NULL);
static DEVICE_ATTR(shmem_boot_prep, 0200, NULL, shmem_boot_prep_store);
static DEVICE_ATTR(pci_optin, 0600, pci_optin_show, pci_optin_store);
static DEVICE_ATTR(s2mpu_grant, 0600, s2mpu_grant_show, s2mpu_grant_store);
static DEVICE_ATTR(sbd_enable, 0600, sbd_enable_show, sbd_enable_store);
static DEVICE_ATTR(sbd_status, 0400, sbd_status_show, NULL);
static DEVICE_ATTR(pktproc_enable, 0600, pktproc_enable_show, pktproc_enable_store);
static DEVICE_ATTR(pktproc_status, 0400, pktproc_status_show, NULL);

static struct attribute *exynos_cpboot_attrs[] = {
	&dev_attr_status.attr,
	&dev_attr_cp_power.attr,
	&dev_attr_ap2cp_wake.attr,
	&dev_attr_pcie_link_ack.attr,
	&dev_attr_pda_active.attr,
	&dev_attr_ap_status.attr,
	&dev_attr_lcd_status.attr,
	&dev_attr_ds_det.attr,
	&dev_attr_uart_noti.attr,
	&dev_attr_ap2cp_msg.attr,
	&dev_attr_cp_mbox.attr,
	&dev_attr_cp_events.attr,
	&dev_attr_shmem_dump.attr,
	&dev_attr_shmem_boot_prep.attr,
	&dev_attr_pci_optin.attr,
	&dev_attr_s2mpu_grant.attr,
	&dev_attr_sbd_enable.attr,
	&dev_attr_sbd_status.attr,
	&dev_attr_pktproc_enable.attr,
	&dev_attr_pktproc_status.attr,
	NULL,
};
ATTRIBUTE_GROUPS(exynos_cpboot);

static int cpboot_sbd_open(struct inode *inode, struct file *filp)
{
	struct cpboot_sbd_ch *ch = container_of(filp->private_data,
						struct cpboot_sbd_ch, misc);
	struct cpboot_sbd *sbd = ch->sbd;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	mutex_lock(&sbd->ctrl_lock);
	if (!sbd->enabled || !sbd->base) {
		mutex_unlock(&sbd->ctrl_lock);
		return -ENODEV;
	}
	sbd->open_cnt++;
	mutex_unlock(&sbd->ctrl_lock);

	filp->private_data = ch;
	return nonseekable_open(inode, filp);
}

static int cpboot_sbd_release(struct inode *inode, struct file *filp)
{
	struct cpboot_sbd_ch *ch = filp->private_data;
	struct cpboot_sbd *sbd = ch->sbd;

	mutex_lock(&sbd->ctrl_lock);
	if (sbd->open_cnt > 0)
		sbd->open_cnt--;
	if (!sbd->open_cnt && !sbd->enabled && sbd->base) {
		unsigned long flags;

		spin_lock_irqsave(&sbd->tx_lock, flags);
		mutex_lock(&sbd->rx_lock);
		iounmap(sbd->base);
		sbd->base = NULL;
		mutex_unlock(&sbd->rx_lock);
		spin_unlock_irqrestore(&sbd->tx_lock, flags);
	}
	mutex_unlock(&sbd->ctrl_lock);
	return 0;
}

static bool cpboot_sbd_has_rx(struct cpboot_sbd_ch *ch)
{
	unsigned long flags;
	bool has;

	spin_lock_irqsave(&ch->q_lock, flags);
	has = !list_empty(&ch->rx_list);
	spin_unlock_irqrestore(&ch->q_lock, flags);
	return has;
}

static ssize_t cpboot_sbd_read(struct file *filp, char __user *ubuf,
			       size_t count, loff_t *ppos)
{
	struct cpboot_sbd_ch *ch = filp->private_data;
	struct cpboot_sbd *sbd = ch->sbd;
	struct cpboot_sbd_pkt *pkt = NULL;
	unsigned long flags;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!count)
		return 0;

	for (;;) {
		spin_lock_irqsave(&ch->q_lock, flags);
		if (!list_empty(&ch->rx_list)) {
			pkt = list_first_entry(&ch->rx_list,
					       struct cpboot_sbd_pkt, node);
			if (count < pkt->len) {
				spin_unlock_irqrestore(&ch->q_lock, flags);
				return -EMSGSIZE;
			}
			list_del(&pkt->node);
			ch->rx_qlen--;
			spin_unlock_irqrestore(&ch->q_lock, flags);
			break;
		}
		spin_unlock_irqrestore(&ch->q_lock, flags);

		if (!READ_ONCE(sbd->enabled))
			return 0;
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;

		ret = wait_event_interruptible(ch->rx_wq,
					       cpboot_sbd_has_rx(ch) ||
					       !READ_ONCE(sbd->enabled));
		if (ret)
			return ret;
	}

	ret = copy_to_user(ubuf, pkt->data, pkt->len) ? -EFAULT : pkt->len;
	kfree(pkt);
	return ret;
}

static ssize_t cpboot_sbd_write(struct file *filp, const char __user *ubuf,
				size_t count, loff_t *ppos)
{
	struct cpboot_sbd_ch *ch = filp->private_data;
	struct cpboot_sbd *sbd = ch->sbd;
	const struct cpboot_sbd_ch_cfg *cfg = ch->cfg;
	void *kbuf;
	int ret;
	int tries = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!count || count > cfg->buf_size)
		return -EINVAL;

	kbuf = kmalloc(count, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	if (copy_from_user(kbuf, ubuf, count)) {
		kfree(kbuf);
		return -EFAULT;
	}

	for (;;) {
		unsigned long flags;

		spin_lock_irqsave(&sbd->tx_lock, flags);
		ret = cpboot_sbd_tx_locked(ch, kbuf, count, NULL);
		spin_unlock_irqrestore(&sbd->tx_lock, flags);
		if (ret != -ENOSPC) {
			kfree(kbuf);
			return ret ? ret : count;
		}

		if (filp->f_flags & O_NONBLOCK) {
			kfree(kbuf);
			return -EAGAIN;
		}
		if (tries++ >= 100) {
			kfree(kbuf);
			return -ETIMEDOUT;
		}

		ret = wait_event_interruptible_timeout(ch->ul_wq,
						       cpboot_sbd_ul_has_space(ch) ||
						       !READ_ONCE(sbd->enabled),
						       msecs_to_jiffies(20));
		if (ret < 0) {
			kfree(kbuf);
			return ret;
		}
	}
}

static __poll_t cpboot_sbd_poll(struct file *filp, poll_table *wait)
{
	struct cpboot_sbd_ch *ch = filp->private_data;
	struct cpboot_sbd *sbd = ch->sbd;
	__poll_t mask = 0;

	poll_wait(filp, &ch->rx_wq, wait);
	poll_wait(filp, &ch->ul_wq, wait);

	if (!READ_ONCE(sbd->enabled))
		return EPOLLHUP | EPOLLERR;

	if (cpboot_sbd_has_rx(ch))
		mask |= EPOLLIN | EPOLLRDNORM;
	if (cpboot_sbd_ul_has_space(ch))
		mask |= EPOLLOUT | EPOLLWRNORM;

	return mask;
}

static const struct file_operations cpboot_sbd_fops = {
	.owner = THIS_MODULE,
	.open = cpboot_sbd_open,
	.release = cpboot_sbd_release,
	.read = cpboot_sbd_read,
	.write = cpboot_sbd_write,
	.poll = cpboot_sbd_poll,
};

static int cpboot_sbd_init_chans(struct exynos_cpboot_ctrl *ctrl)
{
	struct cpboot_sbd *sbd = &ctrl->sbd;
	u32 buf_off = CPBOOT_SBD_ATTR_OFF + CPBOOT_SBD_NUM_CH * 0x40U;
	u32 data_off = CPBOOT_SBD_DATA_OFF;
	unsigned int i;

	BUILD_BUG_ON(CPBOOT_SBD_HDR_OFF + 0x0cU + CPBOOT_SBD_NUM_CH * 16U >
		     CPBOOT_SBD_RP_OFF);
	BUILD_BUG_ON(CPBOOT_SBD_RP_OFF + CPBOOT_SBD_NUM_CH * 8U >
		     CPBOOT_SBD_ATTR_OFF);

	sbd->ctrl = ctrl;
	mutex_init(&sbd->enable_lock);
	mutex_init(&sbd->ctrl_lock);
	spin_lock_init(&sbd->tx_lock);
	mutex_init(&sbd->rx_lock);
	INIT_WORK(&sbd->rx_work, cpboot_sbd_rx_work);

	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		const struct cpboot_sbd_ch_cfg *cfg = &cpboot_sbd_cfgs[i];

		buf_off += ((u32)cfg->ul_slots + cfg->dl_slots) * 8U;
		data_off += ((u32)cfg->ul_slots + cfg->dl_slots) * cfg->buf_size;
		if (buf_off > CPBOOT_SBD_HDR_END ||
		    data_off > CPBOOT_SBD_MIN_SHMEM_SIZE)
			return -EINVAL;
	}

	buf_off = CPBOOT_SBD_ATTR_OFF + CPBOOT_SBD_NUM_CH * 0x40U;
	data_off = CPBOOT_SBD_DATA_OFF;
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		struct cpboot_sbd_ch *ch = &sbd->ch[i];
		const struct cpboot_sbd_ch_cfg *cfg = &cpboot_sbd_cfgs[i];
		u32 ul_buf_bytes = (u32)cfg->ul_slots * 8U;
		u32 dl_buf_bytes = (u32)cfg->dl_slots * 8U;
		u32 ul_data_bytes = (u32)cfg->ul_slots * cfg->buf_size;
		u32 dl_data_bytes = (u32)cfg->dl_slots * cfg->buf_size;
		int ret;

		ch->sbd = sbd;
		ch->cfg = cfg;
		ch->idx = i;
		ch->ul_attr_off = CPBOOT_SBD_ATTR_OFF + i * 0x20U;
		ch->dl_attr_off = CPBOOT_SBD_ATTR_OFF +
				  (CPBOOT_SBD_NUM_CH + i) * 0x20U;
		ch->ul_buf_off = buf_off;
		buf_off += ul_buf_bytes;
		ch->dl_buf_off = buf_off;
		buf_off += dl_buf_bytes;
		ch->ul_data_off = data_off;
		data_off += ul_data_bytes;
		ch->dl_data_off = data_off;
		data_off += dl_data_bytes;

		spin_lock_init(&ch->q_lock);
		INIT_LIST_HEAD(&ch->rx_list);
		init_waitqueue_head(&ch->rx_wq);
		init_waitqueue_head(&ch->ul_wq);

		if (cfg->is_netdev)
			continue;

		ch->misc.minor = MISC_DYNAMIC_MINOR;
		ch->misc.name = cfg->dev_name;
		ch->misc.fops = &cpboot_sbd_fops;
		ch->misc.mode = 0600;
		ch->misc.parent = ctrl->dev;
		ret = misc_register(&ch->misc);
		if (ret)
			dev_warn(ctrl->dev, "failed to register /dev/%s: %d\n",
				 cfg->dev_name, ret);
		else
			ch->registered = true;
	}

	return 0;
}

static void cpboot_register_rmem(struct exynos_cpboot_ctrl *ctrl, unsigned int idx)
{
	struct cpboot_rmem_dev *rdev = &ctrl->rmem[idx];
	struct device *dev = ctrl->dev;
	int ret;

	ret = of_reserved_mem_region_to_resource(dev->of_node, idx, &rdev->res);
	if (ret || !resource_size(&rdev->res))
		return;

	rdev->ctrl = ctrl;
	rdev->res_valid = true;
	rdev->misc.minor = MISC_DYNAMIC_MINOR;
	rdev->misc.name = cpboot_rmem_names[idx];
	rdev->misc.fops = &exynos_cpboot_shmem_fops;
	rdev->misc.mode = 0600;
	rdev->misc.parent = dev;
	ret = misc_register(&rdev->misc);
	if (ret) {
		rdev->res_valid = false;
		dev_warn(dev, "failed to register /dev/%s: %d\n",
			 cpboot_rmem_names[idx], ret);
	}
}

static int exynos_cpboot_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct exynos_cpboot_ctrl *ctrl;
	unsigned long flags;
	int vals[CPBOOT_NUM_GPIOS];
	int i;

	ctrl = devm_kzalloc(dev, sizeof(*ctrl), GFP_KERNEL);
	if (!ctrl)
		return -ENOMEM;

	ctrl->dev = dev;
	mutex_init(&ctrl->lock);

	ctrl->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(ctrl->pinctrl))
		return dev_err_probe(dev, PTR_ERR(ctrl->pinctrl),
				     "failed to get pinctrl\n");
	ctrl->pinctrl_active = pinctrl_lookup_state(ctrl->pinctrl, "active");
	if (IS_ERR(ctrl->pinctrl_active))
		return dev_err_probe(dev, PTR_ERR(ctrl->pinctrl_active),
				     "failed to lookup active pinctrl state\n");

	for (i = 0; i < CPBOOT_NUM_GPIOS; i++) {
		ctrl->gpios[i] = devm_gpiod_get(dev, cpboot_gpio_names[i],
						GPIOD_ASIS);
		if (IS_ERR(ctrl->gpios[i]))
			return dev_err_probe(dev, PTR_ERR(ctrl->gpios[i]),
					     "failed to get %s GPIO\n",
					     cpboot_gpio_names[i]);
	}

	platform_set_drvdata(pdev, ctrl);

	for (i = 0; i < CPBOOT_NUM_RMEM; i++)
		cpboot_register_rmem(ctrl, i);
	ctrl->pktproc.ctrl = ctrl;
	mutex_init(&ctrl->pktproc.lock);
	INIT_WORK(&ctrl->pktproc.rx_work, cpboot_pktproc_rx_work);
	init_waitqueue_head(&ctrl->msi_wq);
	atomic64_set(&ctrl->msi_seq, 0);
	INIT_WORK(&ctrl->evt_notify_work, cpboot_evt_notify_work);
	INIT_WORK(&ctrl->mbox_notify_work, cpboot_mbox_notify_work);
	ctrl->evt_irqs[CPBOOT_EVT_CP_PS_HOLD].ctrl = ctrl;
	ctrl->evt_irqs[CPBOOT_EVT_CP_PS_HOLD].gpio_idx = CPBOOT_CP_PS_HOLD;
	ctrl->evt_irqs[CPBOOT_EVT_CP_PS_HOLD].name = "cpboot-cp-ps-hold";
	ctrl->evt_irqs[CPBOOT_EVT_PHONE_ACTIVE].ctrl = ctrl;
	ctrl->evt_irqs[CPBOOT_EVT_PHONE_ACTIVE].gpio_idx = CPBOOT_PHONE_ACTIVE;
	ctrl->evt_irqs[CPBOOT_EVT_PHONE_ACTIVE].name = "cpboot-phone-active";
	ctrl->evt_irqs[CPBOOT_EVT_CP2AP_WAKE].ctrl = ctrl;
	ctrl->evt_irqs[CPBOOT_EVT_CP2AP_WAKE].gpio_idx = CPBOOT_CP2AP_WAKE;
	ctrl->evt_irqs[CPBOOT_EVT_CP2AP_WAKE].name = "cpboot-cp2ap-wake";
	int ret;

	ret = cpboot_sbd_init_chans(ctrl);
	if (ret) {
		for (i = 0; i < CPBOOT_NUM_RMEM; i++) {
			if (ctrl->rmem[i].res_valid)
				misc_deregister(&ctrl->rmem[i].misc);
		}
		return ret;
	}

	spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
	cpboot_sbd_ctrl = ctrl;
	spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);

	cpboot_read_vals(ctrl, vals);
	dev_info(dev,
		 "bound (stage 0 inert): cp_pwr_on=%d nreset_n=%d pda_active=%d ap2cp_wake=%d cp_ps_hold=%d phone_active=%d cp2ap_wake=%d%s%s\n",
		 vals[CPBOOT_CP_PWR_ON], vals[CPBOOT_NRESET_N],
		 vals[CPBOOT_PDA_ACTIVE], vals[CPBOOT_AP2CP_WAKE],
		 vals[CPBOOT_CP_PS_HOLD], vals[CPBOOT_PHONE_ACTIVE],
		 vals[CPBOOT_CP2AP_WAKE],
		 ctrl->rmem[CPBOOT_RMEM_SHMEM].res_valid ? " /dev/cpboot_shmem" : "",
		 ctrl->rmem[CPBOOT_RMEM_PKTPROC].res_valid ? " /dev/cpboot_pktproc" : "");

	return 0;
}

static void exynos_cpboot_remove(struct platform_device *pdev)
{
	struct exynos_cpboot_ctrl *ctrl = platform_get_drvdata(pdev);
	unsigned long flags;
	int i;

	spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
	if (cpboot_sbd_ctrl == ctrl)
		cpboot_sbd_ctrl = NULL;
	spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);
	wake_up_interruptible_all(&ctrl->msi_wq);

	cpboot_sbd_disable(ctrl);
	cpboot_pktproc_disable(ctrl);
	for (i = 0; i < CPBOOT_SBD_NUM_CH; i++) {
		if (ctrl->sbd.ch[i].registered)
			misc_deregister(&ctrl->sbd.ch[i].misc);
		cpboot_sbd_flush_rx(&ctrl->sbd.ch[i]);
	}
	if (ctrl->sbd.base) {
		iounmap(ctrl->sbd.base);
		ctrl->sbd.base = NULL;
	}

	for (i = 0; i < CPBOOT_NUM_RMEM; i++) {
		if (ctrl->rmem[i].res_valid)
			misc_deregister(&ctrl->rmem[i].misc);
	}

	mutex_lock(&ctrl->lock);
	cpboot_free_event_irqs(ctrl);
	cancel_work_sync(&ctrl->mbox_notify_work);
	for (i = 0; i < CPBOOT_NUM_RMEM; i++) {
		if (ctrl->rmem[i].base) {
			iounmap(ctrl->rmem[i].base);
			ctrl->rmem[i].base = NULL;
		}
	}
	mutex_unlock(&ctrl->lock);
}

static const struct of_device_id exynos_cpboot_of_match[] = {
	{ .compatible = "samsung,c2s-cpboot-ctrl" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos_cpboot_of_match);

static struct platform_driver exynos_cpboot_driver = {
	.probe = exynos_cpboot_probe,
	.remove = exynos_cpboot_remove,
	.driver = {
		.name = "exynos-cpboot-ctrl",
		.of_match_table = exynos_cpboot_of_match,
		.dev_groups = exynos_cpboot_groups,
	},
};

#define CPBOOT_PCI_MAX_MSI	32

struct shannon_cpboot_pci;

struct shannon_cpboot_msi_vec {
	struct shannon_cpboot_pci *priv;
	unsigned int idx;
	int irq;
	atomic_t count;
	char name[28];
};

struct shannon_cpboot_pci {
	struct pci_dev *pdev;
	void __iomem *bar0;
	resource_size_t bar0_len;
	struct mutex lock;
	u32 last_offset;
	u32 last_val;
	bool last_valid;
	atomic_t msi_count;
	int nvec;
	int irq;
	struct shannon_cpboot_msi_vec vecs[CPBOOT_PCI_MAX_MSI];
	struct work_struct msi_notify_work;
};

static int cpboot_sbd_ring_doorbell(u32 val)
{
	unsigned long flags;
	int ret = -ENODEV;

	spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
	if (cpboot_sbd_pci && cpboot_sbd_pci->bar0 &&
	    cpboot_sbd_pci->bar0_len >= 0x60004) {
		iowrite32(val, cpboot_sbd_pci->bar0 + 0x60000);
		wmb();
		ret = 0;
	}
	spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);

	return ret;
}

static void shannon_cpboot_pci_msi_notify_work(struct work_struct *work)
{
	struct shannon_cpboot_pci *priv =
		container_of(work, struct shannon_cpboot_pci, msi_notify_work);

	sysfs_notify(&priv->pdev->dev.kobj, NULL, "msi_count");
}

static irqreturn_t shannon_cpboot_pci_msi_irq(int irq, void *data)
{
	struct shannon_cpboot_msi_vec *vec = data;
	struct shannon_cpboot_pci *priv = vec->priv;
	int count = atomic_inc_return(&priv->msi_count);
	int vcount = atomic_inc_return(&vec->count);
	unsigned long flags;

	if (count <= 8 || (vec->idx > 0 && vcount == 1))
		pci_info(priv->pdev,
			 "Shannon BOOT MSI received (irq=%d vec=%u count=%d vcount=%d)\n",
			 irq, vec->idx, count, vcount);

	spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
	if (cpboot_sbd_ctrl) {
		atomic64_inc(&cpboot_sbd_ctrl->msi_seq);
		wake_up_interruptible(&cpboot_sbd_ctrl->msi_wq);
		if (READ_ONCE(cpboot_sbd_ctrl->sbd.enabled))
			schedule_work(&cpboot_sbd_ctrl->sbd.rx_work);
		if (READ_ONCE(cpboot_sbd_ctrl->pktproc.enabled))
			schedule_work(&cpboot_sbd_ctrl->pktproc.rx_work);
		schedule_work(&cpboot_sbd_ctrl->mbox_notify_work);
	}
	spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);

	schedule_work(&priv->msi_notify_work);
	return IRQ_HANDLED;
}

static ssize_t msi_count_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	int len = 0;
	int i;
	bool any_vec = false;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv)
		return -ENODEV;

	len += sysfs_emit_at(buf, len,
			     "msi_count=%d irq=%d bar0_len=%pa nvec=%d vecs=",
			     atomic_read(&priv->msi_count), priv->irq,
			     &priv->bar0_len, priv->nvec);
	for (i = 0; i < priv->nvec; i++) {
		int vcnt = atomic_read(&priv->vecs[i].count);

		if (!vcnt)
			continue;
		len += sysfs_emit_at(buf, len, "%s%d:%d",
				     any_vec ? "," : "", i, vcnt);
		any_vec = true;
	}
	if (!any_vec)
		len += sysfs_emit_at(buf, len, "none");
	len += sysfs_emit_at(buf, len, "\n");

	return len;
}

static ssize_t bar0_reg_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	u32 off, val;
	bool valid;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv)
		return -ENODEV;

	mutex_lock(&priv->lock);
	off = priv->last_offset;
	val = priv->last_val;
	valid = priv->last_valid;
	mutex_unlock(&priv->lock);

	return sysfs_emit(buf, "offset=%#x val=%#010x valid=%u\n",
			  off, val, valid ? 1U : 0U);
}

static ssize_t bar0_reg_store(struct device *dev,
			      struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	u32 off, val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv || !priv->bar0)
		return -ENODEV;

	ret = kstrtou32(buf, 0, &off);
	if (ret)
		return ret;
	if (!IS_ALIGNED(off, 4) || (resource_size_t)off + 4 > priv->bar0_len)
		return -EINVAL;

	mutex_lock(&priv->lock);
	val = ioread32(priv->bar0 + off);
	priv->last_offset = off;
	priv->last_val = val;
	priv->last_valid = true;
	mutex_unlock(&priv->lock);

	pci_info(priv->pdev, "bar0[%#x] = %#010x\n", off, val);
	return count;
}

static ssize_t bar0_write_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(to_pci_dev(dev));
	char tmp[48];
	char *p, *tok_off, *tok_val;
	u32 off, val;
	int ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!priv || !priv->bar0)
		return -ENODEV;
	if (count >= sizeof(tmp))
		return -EINVAL;

	memcpy(tmp, buf, count);
	tmp[count] = '\0';
	p = skip_spaces(tmp);
	tok_off = strsep(&p, " \t\n\r");
	if (!tok_off || !*tok_off || !p)
		return -EINVAL;
	p = skip_spaces(p);
	tok_val = strsep(&p, " \t\n\r");
	if (!tok_val || !*tok_val)
		return -EINVAL;
	if (p && *skip_spaces(p))
		return -EINVAL;

	ret = kstrtou32(tok_off, 0, &off);
	if (ret)
		return ret;
	ret = kstrtou32(tok_val, 0, &val);
	if (ret)
		return ret;
	if (!IS_ALIGNED(off, 4) || (resource_size_t)off + 4 > priv->bar0_len)
		return -EINVAL;

	mutex_lock(&priv->lock);
	iowrite32(val, priv->bar0 + off);
	wmb();
	priv->last_offset = off;
	priv->last_val = val;
	priv->last_valid = true;
	mutex_unlock(&priv->lock);

	pci_info(priv->pdev, "bar0[%#x] <= %#010x\n", off, val);
	return count;
}

static DEVICE_ATTR(msi_count, 0400, msi_count_show, NULL);
static DEVICE_ATTR(bar0_reg, 0600, bar0_reg_show, bar0_reg_store);
static DEVICE_ATTR(bar0_write, 0200, NULL, bar0_write_store);

static struct attribute *shannon_cpboot_pci_attrs[] = {
	&dev_attr_msi_count.attr,
	&dev_attr_bar0_reg.attr,
	&dev_attr_bar0_write.attr,
	NULL,
};
ATTRIBUTE_GROUPS(shannon_cpboot_pci);

static int shannon_cpboot_pci_probe(struct pci_dev *pdev,
				    const struct pci_device_id *id)
{
	struct shannon_cpboot_pci *priv;
	u16 cmd = 0, msi_ctrl = 0, msi_data = 0;
	u32 addr_lo = 0, addr_hi = 0;
	int msi_cap;
	int nvec;
	int i;
	int ret;

	if (!READ_ONCE(cpboot_pci_optin))
		return -ENODEV;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->pdev = pdev;
	mutex_init(&priv->lock);
	atomic_set(&priv->msi_count, 0);

	ret = pci_enable_device(pdev);
	if (ret) {
		pci_err(pdev, "pci_enable_device failed: %d\n", ret);
		goto err_free_priv;
	}

	ret = pci_request_region(pdev, 0, "shannon-cpboot-pci");
	if (ret) {
		pci_err(pdev, "pci_request_region(BAR0) failed: %d\n", ret);
		goto err_disable_dev;
	}

	priv->bar0_len = pci_resource_len(pdev, 0);
	priv->bar0 = pci_iomap(pdev, 0, 0);
	if (!priv->bar0) {
		pci_err(pdev, "pci_iomap(BAR0) failed\n");
		ret = -ENOMEM;
		goto err_release_bar0;
	}

	pci_set_master(pdev);

	nvec = pci_alloc_irq_vectors(pdev, 1, CPBOOT_PCI_MAX_MSI, PCI_IRQ_MSI);
	if (nvec < 0) {
		pci_err(pdev, "pci_alloc_irq_vectors(MSI) failed: %d\n", nvec);
		ret = nvec;
		goto err_unmap_bar0;
	}

	priv->nvec = nvec;
	priv->irq = pci_irq_vector(pdev, 0);
	INIT_WORK(&priv->msi_notify_work, shannon_cpboot_pci_msi_notify_work);
	for (i = 0; i < nvec; i++) {
		struct shannon_cpboot_msi_vec *vec = &priv->vecs[i];

		vec->priv = priv;
		vec->idx = i;
		vec->irq = pci_irq_vector(pdev, i);
		atomic_set(&vec->count, 0);
		scnprintf(vec->name, sizeof(vec->name),
			  "shannon-cpboot-pci:%d", i);
		ret = request_irq(vec->irq, shannon_cpboot_pci_msi_irq, 0,
				  vec->name, vec);
		if (ret) {
			pci_err(pdev, "request_irq(%d, vec=%d) failed: %d\n",
				vec->irq, i, ret);
			while (i-- > 0)
				free_irq(priv->vecs[i].irq, &priv->vecs[i]);
			goto err_free_vecs;
		}
	}

	pci_set_drvdata(pdev, priv);

	{
		unsigned long flags;

		spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
		cpboot_sbd_pci = priv;
		spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);
	}

	pci_read_config_word(pdev, PCI_COMMAND, &cmd);
	msi_cap = pci_find_capability(pdev, PCI_CAP_ID_MSI);
	if (msi_cap) {
		pci_read_config_word(pdev, msi_cap + PCI_MSI_FLAGS, &msi_ctrl);
		pci_read_config_dword(pdev, msi_cap + PCI_MSI_ADDRESS_LO,
				      &addr_lo);
		if (msi_ctrl & PCI_MSI_FLAGS_64BIT) {
			pci_read_config_dword(pdev,
					      msi_cap + PCI_MSI_ADDRESS_HI,
					      &addr_hi);
			pci_read_config_word(pdev, msi_cap + PCI_MSI_DATA_64,
					     &msi_data);
		} else {
			pci_read_config_word(pdev, msi_cap + PCI_MSI_DATA_32,
					     &msi_data);
		}
	}

	pci_info(pdev,
		 "Shannon BOOT PCI opt-in enabled: cmd=%#06x nvec=%d irq=%d bar0=%pa msi_cap=%#x ctrl=%#06x addr=%#x:%08x data=%#06x\n",
		 cmd, nvec, priv->irq, &priv->bar0_len, msi_cap, msi_ctrl,
		 addr_hi, addr_lo, msi_data);
	return 0;

err_free_vecs:
	pci_free_irq_vectors(pdev);
err_unmap_bar0:
	pci_iounmap(pdev, priv->bar0);
err_release_bar0:
	pci_release_region(pdev, 0);
err_disable_dev:
	pci_disable_device(pdev);
err_free_priv:
	kfree(priv);
	return ret;
}

static void shannon_cpboot_pci_remove(struct pci_dev *pdev)
{
	struct shannon_cpboot_pci *priv = pci_get_drvdata(pdev);
	unsigned long flags;

	if (priv) {
		int i;

		spin_lock_irqsave(&cpboot_sbd_pci_lock, flags);
		if (cpboot_sbd_pci == priv)
			cpboot_sbd_pci = NULL;
		spin_unlock_irqrestore(&cpboot_sbd_pci_lock, flags);

		pci_set_drvdata(pdev, NULL);
		for (i = 0; i < priv->nvec; i++)
			free_irq(priv->vecs[i].irq, &priv->vecs[i]);
		cancel_work_sync(&priv->msi_notify_work);
		pci_free_irq_vectors(pdev);
		pci_iounmap(pdev, priv->bar0);
		pci_release_region(pdev, 0);
		pci_disable_device(pdev);
		kfree(priv);
	} else {
		pci_free_irq_vectors(pdev);
		pci_disable_device(pdev);
	}
	pci_info(pdev, "Shannon BOOT PCI opt-in disabled\n");
}

static const struct pci_device_id shannon_cpboot_pci_ids[] = {
	{
		PCI_DEVICE(PCI_VENDOR_ID_SAMSUNG, 0xa5a5),
		.class = PCI_CLASS_COMMUNICATION_MODEM << 8,
		.class_mask = 0xffff00,
	},
	{ }
};

static struct pci_driver shannon_cpboot_pci_driver = {
	.name = "shannon-cpboot-pci",
	.id_table = shannon_cpboot_pci_ids,
	.probe = shannon_cpboot_pci_probe,
	.remove = shannon_cpboot_pci_remove,
	.dev_groups = shannon_cpboot_pci_groups,
};

static int __init exynos_cpboot_init(void)
{
	int ret;

	ret = platform_driver_register(&exynos_cpboot_driver);
	if (ret)
		return ret;

	ret = pci_register_driver(&shannon_cpboot_pci_driver);
	if (ret) {
		platform_driver_unregister(&exynos_cpboot_driver);
		return ret;
	}

	return 0;
}

static void __exit exynos_cpboot_exit(void)
{
	pci_unregister_driver(&shannon_cpboot_pci_driver);
	platform_driver_unregister(&exynos_cpboot_driver);
}

module_init(exynos_cpboot_init);
module_exit(exynos_cpboot_exit);

MODULE_DESCRIPTION("Exynos Shannon 5123 CP boot GPIO controller");
MODULE_LICENSE("GPL");
