/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * linux/arch/arm64/include/asm/neon.h
 *
 * Copyright (C) 2013 Linaro Ltd <ard.biesheuvel@linaro.org>
 */

#ifndef __ASM_NEON_H
#define __ASM_NEON_H

#include <linux/types.h>
#include <asm/fpsimd.h>

#define cpu_has_neon()		system_supports_fpsimd()

void kernel_neon_begin(void);
void kernel_neon_end(void);

#ifdef CONFIG_USE_VECTORIZED_COPY
bool kernel_fpsimd_begin(void);
void kernel_fpsimd_end(void);
/* Functions to use in non-preemptible context */
void _kernel_fpsimd_save(struct fpsimd_state *state);
void _kernel_fpsimd_load(struct fpsimd_state *state);
#else
bool kernel_fpsimd_begin(void)
{
	return false;
}

void kernel_fpsimd_end(void)
{
}

/* Functions to use in non-preemptible context */
void _kernel_fpsimd_save(struct fpsimd_state *state)
{
	(void) state;
}

void _kernel_fpsimd_load(struct fpsimd_state *state)
{
	(void) state;
}
#endif

#endif /* ! __ASM_NEON_H */
