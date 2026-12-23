/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
NTSTATUS RtlStringCchPrintfW(WCHAR *b, SIZE_T n, PCWSTR f, ...);
NTSTATUS RtlUnicodeStringPrintf(PUNICODE_STRING u, PCWSTR f, ...);
#define RtlInitEmptyUnicodeString(u, b, n) ((u)->Buffer = (b), (u)->Length = 0, (u)->MaximumLength = (USHORT)(n))
