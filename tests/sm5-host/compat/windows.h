/* SPDX-License-Identifier: GPL-2.0-only */
/* The few Windows types the frontend's shader files see. */
#ifndef COMPAT_WINDOWS_H
#define COMPAT_WINDOWS_H
#include <stdint.h>
typedef uint32_t UINT;
typedef int32_t LONG;
typedef int32_t INT;
typedef float FLOAT;
typedef LONG HRESULT;
typedef LONG NTSTATUS;
#define CONST const
#endif
