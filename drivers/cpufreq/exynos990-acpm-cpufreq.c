// SPDX-License-Identifier: GPL-2.0-only
/*
 * Exynos990 ACPM cpufreq driver.
 *
 * Drives the three CPU clusters (CPUCL0/1/2) via the ACPM DVFS channel (ch 5).
 * ACPM firmware performs the matching voltage transition for each cluster.
 */
#include <linux/cpufreq.h>
#include <linux/err.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/units.h>

#define EXYNOS990_ACPM_DVFS_DEFAULT_CHAN	5

struct exynos990_cluster {
	unsigned int acpm_id;		/* CPUCL0=2, CPUCL1=3, CPUCL2=4 */
	unsigned int first_cpu;
	unsigned int last_cpu;
	const unsigned int *khz;	/* ascending frequency table (kHz) */
	unsigned int n;
	unsigned int cur_khz;
};

static const unsigned int cl0_khz[] = {
	442000, 650000, 858000, 1066000, 1274000, 1482000, 1690000, 1898000, 2002000
};
static const unsigned int cl1_khz[] = {
	507000, 693000, 862000, 1063000, 1264000, 1466000, 1670000, 1872000,
	2074000, 2276000, 2478000, 2600000
};
static const unsigned int cl2_khz[] = {
	546000, 754000, 1014000, 1248000, 1456000, 1690000, 1898000, 2106000,
	2340000, 2548000, 2730000
};

static struct exynos990_cluster exynos990_clusters[] = {
	{ 2, 0, 3, cl0_khz, ARRAY_SIZE(cl0_khz), 0 },
	{ 3, 4, 5, cl1_khz, ARRAY_SIZE(cl1_khz), 0 },
	{ 4, 6, 7, cl2_khz, ARRAY_SIZE(cl2_khz), 0 },
};

static struct acpm_handle *exynos990_acpm;
static u32 exynos990_dvfs_chan = EXYNOS990_ACPM_DVFS_DEFAULT_CHAN;

static struct exynos990_cluster *cluster_for_cpu(unsigned int cpu)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(exynos990_clusters); i++)
		if (cpu >= exynos990_clusters[i].first_cpu &&
		    cpu <= exynos990_clusters[i].last_cpu)
			return &exynos990_clusters[i];
	return NULL;
}

static int exynos990_target_index(struct cpufreq_policy *policy,
				  unsigned int index)
{
	struct exynos990_cluster *cl = policy->driver_data;
	unsigned int khz = policy->freq_table[index].frequency;
	int ret;

	ret = exynos990_acpm->ops.dvfs_ops.set_rate(exynos990_acpm,
						    exynos990_dvfs_chan,
						    cl->acpm_id,
						    (unsigned long)khz * HZ_PER_KHZ);
	if (!ret)
		cl->cur_khz = khz;

	return ret;
}

static unsigned int exynos990_get(unsigned int cpu)
{
	struct exynos990_cluster *cl = cluster_for_cpu(cpu);

	if (!cl)
		return 0;

	return cl->cur_khz ? cl->cur_khz : cl->khz[cl->n - 1];
}

static int exynos990_cpufreq_init(struct cpufreq_policy *policy)
{
	struct exynos990_cluster *cl = cluster_for_cpu(policy->cpu);
	struct cpufreq_frequency_table *ft;
	unsigned int i, cpu;

	if (!cl)
		return -ENODEV;

	ft = kcalloc(cl->n + 1, sizeof(*ft), GFP_KERNEL);
	if (!ft)
		return -ENOMEM;

	for (i = 0; i < cl->n; i++)
		ft[i].frequency = cl->khz[i];
	ft[cl->n].frequency = CPUFREQ_TABLE_END;

	for (cpu = cl->first_cpu; cpu <= cl->last_cpu; cpu++)
		if (cpu_possible(cpu))
			cpumask_set_cpu(cpu, policy->cpus);

	policy->freq_table = ft;
	policy->driver_data = cl;
	policy->cpuinfo.transition_latency = 2 * NSEC_PER_MSEC;

	if (!cl->cur_khz)
		cl->cur_khz = cl->khz[cl->n - 1];

	return 0;
}

static void exynos990_cpufreq_exit(struct cpufreq_policy *policy)
{
	kfree(policy->freq_table);
}

static struct cpufreq_driver exynos990_cpufreq_driver = {
	.name		= "exynos990-acpm",
	.flags		= CPUFREQ_NEED_INITIAL_FREQ_CHECK |
			  CPUFREQ_HAVE_GOVERNOR_PER_POLICY |
			  CPUFREQ_IS_COOLING_DEV,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= exynos990_target_index,
	.get		= exynos990_get,
	.init		= exynos990_cpufreq_init,
	.exit		= exynos990_cpufreq_exit,
};

static int exynos990_acpm_cpufreq_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *acpm_np;
	int ret;

	acpm_np = dev->parent ? dev->parent->of_node : NULL;
	if (!acpm_np)
		return -ENODEV;

	of_property_read_u32(dev->of_node, "acpm-ipc-channel",
			     &exynos990_dvfs_chan);

	exynos990_acpm = devm_acpm_get_by_node(dev, acpm_np);
	if (IS_ERR(exynos990_acpm))
		return dev_err_probe(dev, PTR_ERR(exynos990_acpm),
				     "failed to acquire ACPM handle\n");

	ret = cpufreq_register_driver(&exynos990_cpufreq_driver);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to register cpufreq driver\n");

	dev_info(dev, "registered (ACPM DVFS ch %u)\n", exynos990_dvfs_chan);
	return 0;
}

static void exynos990_acpm_cpufreq_remove(struct platform_device *pdev)
{
	cpufreq_unregister_driver(&exynos990_cpufreq_driver);
}

static const struct of_device_id exynos990_acpm_cpufreq_match[] = {
	{ .compatible = "samsung,exynos990-acpm-cpufreq" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos990_acpm_cpufreq_match);

static struct platform_driver exynos990_acpm_cpufreq_driver = {
	.probe	= exynos990_acpm_cpufreq_probe,
	.remove	= exynos990_acpm_cpufreq_remove,
	.driver	= {
		.name		= "exynos990-acpm-cpufreq",
		.of_match_table	= exynos990_acpm_cpufreq_match,
	},
};
module_platform_driver(exynos990_acpm_cpufreq_driver);

MODULE_DESCRIPTION("Exynos990 ACPM cpufreq driver");
MODULE_LICENSE("GPL");
