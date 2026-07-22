// SPDX-License-Identifier: GPL-2.0
/*
 * Three ways out of a garbled console: sysfs enabled=0, the sysrq key, and
 * a dead-man timer that reverts to bypass unless keepalive is written in
 * time. Sysrq and the timer fire in atomic context, so everything on this
 * path is flag flips and a work kick; the worker does the repaint.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/sysrq.h>
#include <linux/timer.h>

#include "phosphene.h"

static char *sysrq_key = "a";
module_param(sysrq_key, charp, 0);
MODULE_PARM_DESC(sysrq_key, "sysrq key toggling bypass, 0 disables");

static bool phos_sysrq_registered;

/* pairs the enabled flip with its timer so racing togglers (sysfs vs
 * sysrq vs the timer itself) cannot strand an armed dead-man
 */
static DEFINE_SPINLOCK(phos_toggle_lock);

void phos_set_enabled(bool on, const char *why)
{
	unsigned long flags;
	int was;

	spin_lock_irqsave(&phos_toggle_lock, flags);
	was = atomic_xchg(&phos.enabled, on);
	if (was != on) {
		if (on && READ_ONCE(phos.enable_timeout))
			mod_timer(&phos.deadman,
				  jiffies +
				  READ_ONCE(phos.enable_timeout) * HZ);
		else if (!on)
			timer_delete(&phos.deadman);
	}
	spin_unlock_irqrestore(&phos_toggle_lock, flags);

	if (was == on)
		return;

	phos_damage(0, phos.height);
	phos_kick();
	pr_info("%s (%s)\n", on ? "effects on" : "bypass", why);
}

void phos_keepalive(void)
{
	unsigned long flags;

	spin_lock_irqsave(&phos_toggle_lock, flags);
	if (atomic_read(&phos.enabled) && READ_ONCE(phos.enable_timeout))
		mod_timer(&phos.deadman,
			  jiffies + READ_ONCE(phos.enable_timeout) * HZ);
	spin_unlock_irqrestore(&phos_toggle_lock, flags);
}

/* sysfs post hook: writing 0 disarms a pending dead-man, a new value
 * re-arms it while effects are on
 */
int phos_timeout_changed(void)
{
	unsigned long flags;
	int t;

	spin_lock_irqsave(&phos_toggle_lock, flags);
	t = READ_ONCE(phos.enable_timeout);
	if (!t)
		timer_delete(&phos.deadman);
	else if (atomic_read(&phos.enabled))
		mod_timer(&phos.deadman, jiffies + t * HZ);
	spin_unlock_irqrestore(&phos_toggle_lock, flags);
	return 0;
}

static void phos_deadman_fire(struct timer_list *t)
{
	pr_warn("no keepalive within %ds, reverting to bypass\n",
		READ_ONCE(phos.enable_timeout));
	phos_set_enabled(false, "deadman");
}

static void phos_sysrq_handler(u8 key)
{
	phos_set_enabled(!atomic_read(&phos.enabled), "sysrq");
}

static const struct sysrq_key_op phos_sysrq_op = {
	.handler	= phos_sysrq_handler,
	.help_msg	= "phosphene-toggle(a)",
	.action_msg	= "Toggling phosphene",
	.enable_mask	= SYSRQ_ENABLE_KEYBOARD,
};

int phos_toggle_init(void)
{
	char key = sysrq_key ? sysrq_key[0] : '0';

	timer_setup(&phos.deadman, phos_deadman_fire, 0);

	if (key == '0' || key == '\0')
		return 0;

	if (register_sysrq_key(key, &phos_sysrq_op)) {
		pr_warn("sysrq key '%c' unavailable, running without\n", key);
		return 0;
	}

	phos_sysrq_registered = true;
	pr_info("sysrq-%c toggles bypass\n", key);
	return 0;
}

void phos_toggle_exit(void)
{
	if (phos_sysrq_registered)
		unregister_sysrq_key(sysrq_key[0], &phos_sysrq_op);
	timer_delete_sync(&phos.deadman);
}
