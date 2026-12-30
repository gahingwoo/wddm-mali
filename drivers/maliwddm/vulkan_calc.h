/*
 * vulkan_calc.h - is Vulkan on (docs/dev/VULKAN.md, section 11)? No kernel
 * headers: tests/vulkan-host.
 *
 * The setting G610Vulkan: 0 off, anything else on. Where it is not set, the
 * RK3588 has Vulkan. The other chips' GPU has no command stream groups to
 * give away, and their Vulkan 1.0 is switched on in the program's own
 * environment. The INF never writes the value: what a user set stays.
 *
 * Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#pragma once

#include "../../include/maliwddm_abi.h"

/* What to read the setting with. */
static __inline unsigned long MwVulkanDefault(int Rk3588)
{
    return Rk3588 ? MW_G610_VULKAN_DEFAULT : 0;
}

/* May a process make groups of its own? */
static __inline unsigned long MwVulkanOn(int Rk3588, unsigned long Setting)
{
    return Rk3588 && Setting != 0 ? 1 : 0;
}
