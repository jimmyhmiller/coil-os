/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Linux reports WARN and BUG with an invalid instruction and a kernel trap
 * handler. This image has no trap handler, so use the generic versions, which
 * call warn_slowpath_fmt() and panic().
 */
#ifndef _ASM_X86_BUG_H
#define _ASM_X86_BUG_H

#include <linux/stringify.h>
#include <linux/instrumentation.h>
#include <asm-generic/bug.h>

#endif
