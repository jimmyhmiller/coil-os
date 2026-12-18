/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Coil OS polls the card and runs this image on one processor without
 * preemption, so there is no interrupt to hold off. Track the flag in software
 * and never change the processor's own interrupt state.
 */
#ifndef _X86_IRQFLAGS_H_
#define _X86_IRQFLAGS_H_

#ifndef __ASSEMBLY__
#include <linux/compiler.h>

extern unsigned long linux_irqs_disabled;

static __always_inline unsigned long arch_local_save_flags(void)
{
	return linux_irqs_disabled;
}

static __always_inline void arch_local_irq_restore(unsigned long flags)
{
	barrier();
	linux_irqs_disabled = flags;
}

static __always_inline void arch_local_irq_disable(void)
{
	linux_irqs_disabled = 1;
	barrier();
}

static __always_inline void arch_local_irq_enable(void)
{
	barrier();
	linux_irqs_disabled = 0;
}

static __always_inline unsigned long arch_local_irq_save(void)
{
	unsigned long flags = linux_irqs_disabled;

	arch_local_irq_disable();
	return flags;
}

static __always_inline int arch_irqs_disabled_flags(unsigned long flags)
{
	return flags != 0;
}

static __always_inline int arch_irqs_disabled(void)
{
	return arch_irqs_disabled_flags(linux_irqs_disabled);
}
#endif /* !__ASSEMBLY__ */

#endif
