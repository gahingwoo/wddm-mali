/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The firmware's "GPU clock limit", one format and one check for every
 * SoC (RK3576: adapter.c's G52 governor; RK3588: r88dvfs.c). Decisions
 * only, plain C with no WDK header: tests/gpufw-host.
 *
 * The firmware raises vdd_gpu before the OS, reads it back and says in the
 * _DSD of GPU0 (device properties, UUID daffd814-6eba-4d8c-8a91-
 * bc9bbf4aa301) what it then allows:
 *
 *   "gpu-clock-limit-mhz"    Integer, the highest operating point, in MHz
 *   "gpu-supply-microvolt"   Integer, the rail as read back, in microvolts
 *
 * The driver never writes the PMIC, so the rail stays at that value
 * whatever the clock. Both absent is firmware without the option.
 *
 * The firmware's word is not taken on trust: MwFwGpuLimit refuses what is
 * outside the SoC's operating points in mainline Linux or the regulator's
 * device tree range, and a limit the rail it names does not cover. Refused
 * or absent gives the SoC's default, the behaviour before the option.
 */
#pragma once

#ifdef _MSC_VER
#define MW_FW_INLINE static __inline
#else
#define MW_FW_INLINE static inline
#endif

#define MW_FW_GPU_DSD_UUID      "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"
#define MW_FW_GPU_PROP_LIMIT    "gpu-clock-limit-mhz"
#define MW_FW_GPU_PROP_RAIL     "gpu-supply-microvolt"
#define MW_FW_GPU_ABSENT        0xFFFFFFFFul

typedef struct {
    unsigned Mhz;
    unsigned long Uv;           /* opp-microvolt, the target */
} MW_FW_GPU_OPP;

typedef struct {
    const MW_FW_GPU_OPP *Opp;   /* mainline's table, rising */
    unsigned N;
    unsigned long RegMinUv;     /* regulator-min-microvolt of vdd_gpu */
    unsigned long RegMaxUv;     /* regulator-max-microvolt */
    unsigned DefaultMhz;        /* without the firmware's word */
    unsigned long DefaultUv;
} MW_FW_GPU_SOC;

/* The supply a rate needs: that of the lowest operating point at or above
 * it. 0: above the table. */
MW_FW_INLINE unsigned long MwFwGpuRequiredUv(const MW_FW_GPU_SOC *S, unsigned long Hz)
{
    unsigned i;

    for (i = 0; i < S->N; i++)
        if (Hz <= (unsigned long)S->Opp[i].Mhz * 1000000ul)
            return S->Opp[i].Uv;
    return 0;
}

/* The highest voltage any operating point asks for: more unlocks nothing. */
MW_FW_INLINE unsigned long MwFwGpuHardMaxUv(const MW_FW_GPU_SOC *S)
{
    unsigned long uv = 0;
    unsigned i;

    for (i = 0; i < S->N; i++)
        if (S->Opp[i].Uv > uv)
            uv = S->Opp[i].Uv;
    return uv;
}

/* Returns 1 when the firmware's values were taken. */
MW_FW_INLINE int MwFwGpuLimit(const MW_FW_GPU_SOC *S, unsigned long FwMaxMhz, unsigned long FwRailUv,
                              unsigned long *TopHz, unsigned long *RailUv)
{
    unsigned long need;

    *TopHz = (unsigned long)S->DefaultMhz * 1000000ul;
    *RailUv = S->DefaultUv;
    if (S->N == 0 || FwMaxMhz == MW_FW_GPU_ABSENT || FwRailUv == MW_FW_GPU_ABSENT)
        return 0;
    if (FwRailUv < S->DefaultUv || FwRailUv < S->RegMinUv || FwRailUv > S->RegMaxUv ||
        FwRailUv > MwFwGpuHardMaxUv(S))
        return 0;
    if (FwMaxMhz < S->DefaultMhz || FwMaxMhz > S->Opp[S->N - 1].Mhz)
        return 0;
    need = MwFwGpuRequiredUv(S, FwMaxMhz * 1000000ul);
    if (need == 0 || need > FwRailUv)
        return 0;
    *TopHz = FwMaxMhz * 1000000ul;
    *RailUv = FwRailUv;
    return 1;
}

/* The two properties out of an evaluated _DSD, as Windows returns it: a
 * row of ACPI_METHOD_ARGUMENTs (acpiioct.h: USHORT Type, USHORT DataLength,
 * then the data, never less than four bytes of it), the UUID's buffer
 * first, then the package of { name, integer } packages. Args is the first
 * argument, Len the bytes from there to the end of the output. What is
 * missing or does not fit stays MW_FW_GPU_ABSENT; nothing is read past
 * Len. */
#define MW_FW_ARG_INTEGER   0u
#define MW_FW_ARG_STRING    1u
#define MW_FW_ARG_BUFFER    2u
#define MW_FW_ARG_PACKAGE   3u

MW_FW_INLINE unsigned MwFwU16(const unsigned char *P)
{
    return (unsigned)P[0] | ((unsigned)P[1] << 8);
}

/* The argument at Off: its type and data, 0 when it does not fit in Len. */
MW_FW_INLINE int MwFwArg(const unsigned char *B, unsigned long Len, unsigned long Off, unsigned *Type,
                         unsigned long *Data, unsigned long *DataLen, unsigned long *Next)
{
    unsigned long n;

    if (Off > Len || Len - Off < 8)
        return 0;
    *Type = MwFwU16(B + Off);
    n = MwFwU16(B + Off + 2);
    if (n > Len - Off - 4)
        return 0;
    *Data = Off + 4;
    *DataLen = n;
    *Next = Off + 4 + (n < 4 ? 4 : n);
    return 1;
}

MW_FW_INLINE int MwFwKeyIs(const unsigned char *K, unsigned long KLen, const char *Name)
{
    unsigned long i;

    for (i = 0; Name[i] != 0; i++)
        if (i >= KLen || K[i] != (unsigned char)Name[i])
            return 0;
    return i == KLen || K[i] == 0;
}

MW_FW_INLINE void MwFwGpuParse(const unsigned char *Args, unsigned long Len, unsigned long *MaxMhz,
                               unsigned long *RailUv)
{
    unsigned type, kt, vt;
    unsigned long data, dlen, next, off, end, kd, kl, kn, vd, vl, vn, val;

    *MaxMhz = MW_FW_GPU_ABSENT;
    *RailUv = MW_FW_GPU_ABSENT;
    if (!MwFwArg(Args, Len, 0, &type, &data, &dlen, &next) || type != MW_FW_ARG_BUFFER)
        return;
    if (!MwFwArg(Args, Len, next, &type, &data, &dlen, &next) || type != MW_FW_ARG_PACKAGE)
        return;
    end = data + dlen;
    for (off = data; MwFwArg(Args, end, off, &type, &data, &dlen, &next); off = next) {
        if (type != MW_FW_ARG_PACKAGE)
            continue;
        if (!MwFwArg(Args, data + dlen, data, &kt, &kd, &kl, &kn) || kt != MW_FW_ARG_STRING)
            continue;
        if (!MwFwArg(Args, data + dlen, kn, &vt, &vd, &vl, &vn) || vt != MW_FW_ARG_INTEGER || vl < 4)
            continue;
        val = (unsigned long)Args[vd] | ((unsigned long)Args[vd + 1] << 8) | ((unsigned long)Args[vd + 2] << 16) |
              ((unsigned long)Args[vd + 3] << 24);
        if (vl >= 8 && (Args[vd + 4] | Args[vd + 5] | Args[vd + 6] | Args[vd + 7]) != 0)
            continue;                   /* more than 32 bits: not a value of ours */
        if (MwFwKeyIs(Args + kd, kl, MW_FW_GPU_PROP_LIMIT))
            *MaxMhz = val;
        else if (MwFwKeyIs(Args + kd, kl, MW_FW_GPU_PROP_RAIL))
            *RailUv = val;
    }
}

/* ---- RK3576, Mali-G52 ----
 * Mainline rk3576.dtsi gpu_opp_table (opp-300000000 to opp-950000000) and
 * vdd_gpu_s0 (RK806 dcdc-reg5, 550 to 900 mV on the TaishanPi 3M, CM5 and
 * ROCK 4D). Without the firmware's word: 600 MHz, the top of the points
 * that ask for the lowest voltage, 700 mV.
 *
 * What the CRU can give is less than the table: clk_gpu_src_pre takes
 * GPLL (1188 MHz), CPLL (1000 MHz), AUPLL, SPLL (702 MHz) or LPLL with a
 * divider. AUPLL is audio's and LPLL the A53 cluster's, and GPLL and CPLL
 * undivided are above 950 MHz, so the highest rate that disturbs nobody is
 * SPLL / 1 = 702 MHz, which runs under the 800 MHz point (775 mV). 800,
 * 900 and 950 MHz themselves come only from the GPU's PVTPLL, which
 * mainline reaches through BL31 (SCMI_CLK_GPU); this driver has no such
 * call, so MW_FW_G52_CRU_MAX_HZ is its ceiling whatever the firmware
 * allows. */
static const MW_FW_GPU_OPP MwFwG52Opp[] = {
    { 300, 700000ul }, { 400, 700000ul }, { 500, 700000ul }, { 600, 700000ul },
    { 700, 725000ul }, { 800, 775000ul }, { 900, 825000ul }, { 950, 850000ul },
};

static const MW_FW_GPU_SOC MwFwG52Soc = {
    MwFwG52Opp, sizeof(MwFwG52Opp) / sizeof(MwFwG52Opp[0]), 550000ul, 900000ul, 600, 700000ul,
};

#define MW_FW_G52_CRU_MAX_HZ    702000000ul     /* SPLL / 1 */
#define MW_FW_G52_SAFE_HZ       594000000ul     /* GPLL / 2: reset, power-off, too hot, a fault */

/* The governor's ceiling on the RK3576: what the firmware allows, no more
 * than the CRU gives without the PVTPLL, and the safe clock while Hot (the
 * temperature guard) or after a fault. */
MW_FW_INLINE unsigned long MwFwG52TopHz(unsigned long FwMaxMhz, unsigned long FwRailUv, int Hot)
{
    unsigned long top, rail;

    (void)MwFwGpuLimit(&MwFwG52Soc, FwMaxMhz, FwRailUv, &top, &rail);
    if (top > MW_FW_G52_CRU_MAX_HZ)
        top = MW_FW_G52_CRU_MAX_HZ;
    if (MwFwGpuRequiredUv(&MwFwG52Soc, top) > rail)
        top = (unsigned long)MwFwG52Soc.DefaultMhz * 1000000ul;
    if (Hot && top > MW_FW_G52_SAFE_HZ)
        top = MW_FW_G52_SAFE_HZ;
    return top;
}
