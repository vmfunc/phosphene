// SPDX-License-Identifier: GPL-2.0

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#include "phosphene.h"

static struct kobject *phos_kobj;

struct phos_knob {
	struct kobj_attribute kattr;
	int min;
	int max;
	int *val;
	int (*post)(void);
};

static ssize_t phos_knob_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	struct phos_knob *k = container_of(attr, struct phos_knob, kattr);

	return sysfs_emit(buf, "%d\n", READ_ONCE(*k->val));
}

static ssize_t phos_knob_store(struct kobject *kobj,
			       struct kobj_attribute *attr, const char *buf,
			       size_t count)
{
	struct phos_knob *k = container_of(attr, struct phos_knob, kattr);
	int v, ret;

	ret = kstrtoint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < k->min || v > k->max)
		return -ERANGE;

	mutex_lock(&phos.lock);
	WRITE_ONCE(*k->val, v);
	mutex_unlock(&phos.lock);

	if (k->post) {
		ret = k->post();
		if (ret)
			return ret;
	}
	phos_damage(0, phos.height);
	phos_kick();
	return count;
}

#define PHOS_KNOB(_name, _min, _max, _val, _post)			\
	{								\
		.kattr = __ATTR(_name, 0644, phos_knob_show,		\
				phos_knob_store),			\
		.min = (_min),						\
		.max = (_max),						\
		.val = (_val),						\
		.post = (_post),					\
	}

static struct phos_knob phos_knobs[] = {
	PHOS_KNOB(refresh_hz, PHOS_MIN_HZ, PHOS_MAX_HZ, &phos.refresh_hz,
		  NULL),
	PHOS_KNOB(enable_timeout, 0, PHOS_MAX_TIMEOUT, &phos.enable_timeout,
		  phos_timeout_changed),
	PHOS_KNOB(scanline_intensity, 0, 256, &phos.cfg.scanline, NULL),
	PHOS_KNOB(mask, 0, 2, &phos.cfg.mask, NULL),
	PHOS_KNOB(curvature, -128, 127, &phos.cfg.curvature,
		  phos_lut_rebuild),
	PHOS_KNOB(aberration, 0, 64, &phos.cfg.aberration, NULL),
	PHOS_KNOB(vignette, 0, 256, &phos.cfg.vignette, NULL),
	PHOS_KNOB(persistence, 0, 255, &phos.cfg.persistence,
		  phos_update_decay),
	PHOS_KNOB(flicker, 0, 64, &phos.cfg.flicker, NULL),
	PHOS_KNOB(bloom, 0, 255, &phos.cfg.bloom, NULL),
};

static ssize_t preset_show(struct kobject *kobj, struct kobj_attribute *attr,
			   char *buf)
{
	ssize_t ret;

	mutex_lock(&phos.lock);
	ret = sysfs_emit(buf, "%s\n", phos.preset);
	mutex_unlock(&phos.lock);
	return ret;
}

static ssize_t preset_store(struct kobject *kobj,
			    struct kobj_attribute *attr, const char *buf,
			    size_t count)
{
	int ret = phos_apply_preset(buf);

	return ret ? ret : count;
}

static struct kobj_attribute phos_attr_preset = __ATTR_RW(preset);

static ssize_t enabled_show(struct kobject *kobj,
			    struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", atomic_read(&phos.enabled));
}

static ssize_t enabled_store(struct kobject *kobj,
			     struct kobj_attribute *attr, const char *buf,
			     size_t count)
{
	bool v;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;

	phos_set_enabled(v, "sysfs");
	return count;
}

static struct kobj_attribute phos_attr_enabled = __ATTR_RW(enabled);

static ssize_t keepalive_store(struct kobject *kobj,
			       struct kobj_attribute *attr, const char *buf,
			       size_t count)
{
	phos_keepalive();
	return count;
}

static struct kobj_attribute phos_attr_keepalive = __ATTR_WO(keepalive);

static ssize_t stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			  char *buf)
{
	char src[8] = "inplace";

	if (phos.info)
		snprintf(src, sizeof(src), "fb%d", phos.info->node);

	return sysfs_emit(buf,
			  "frames %llu\ndropped %llu\nlast_us %u\navg_us %u\nmode %s %ux%u@%d -> %s\nstate %s\n",
			  phos.frames, phos.dropped, phos.last_us,
			  phos.avg_us, src, phos.width, phos.height,
			  READ_ONCE(phos.refresh_hz), phos.out.desc,
			  atomic_read(&phos.enabled) ? "effects" : "bypass");
}

static struct kobj_attribute phos_attr_stats = __ATTR_RO(stats);

static struct attribute *phos_attrs[] = {
	&phos_attr_enabled.attr,
	&phos_attr_keepalive.attr,
	&phos_attr_preset.attr,
	&phos_attr_stats.attr,
	NULL,
};

static const struct attribute_group phos_attr_group = {
	.attrs = phos_attrs,
};

int phos_sysfs_init(void)
{
	int i, ret;

	phos_kobj = kobject_create_and_add("phosphene", kernel_kobj);
	if (!phos_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(phos_kobj, &phos_attr_group);
	if (ret)
		goto err_kobj;

	for (i = 0; i < ARRAY_SIZE(phos_knobs); i++) {
		ret = sysfs_create_file(phos_kobj,
					&phos_knobs[i].kattr.attr);
		if (ret)
			goto err_knobs;
	}
	return 0;

err_knobs:
	while (--i >= 0)
		sysfs_remove_file(phos_kobj, &phos_knobs[i].kattr.attr);
	sysfs_remove_group(phos_kobj, &phos_attr_group);
err_kobj:
	kobject_put(phos_kobj);
	return ret;
}

void phos_sysfs_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(phos_knobs); i++)
		sysfs_remove_file(phos_kobj, &phos_knobs[i].kattr.attr);
	sysfs_remove_group(phos_kobj, &phos_attr_group);
	kobject_put(phos_kobj);
}
