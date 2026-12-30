/* SPDX-License-Identifier: MIT */
#ifndef VENICE_CONTROL_LEVELS_H
#define VENICE_CONTROL_LEVELS_H

#include <stdbool.h>
#include <stdint.h>

/* Reverse-indexed performance levels for the three Venice domains. */
static const unsigned dv_idle[3]={28,17,19};
static const unsigned dv_cool[3]={32,21,23};

static const unsigned dv2_peak[3]={0,0,0};
static const unsigned dv2_burst_alt0=3u;      /* d0 4704.0 MHz for 90..94% busy bursts */
static const unsigned dv2_sust[3]={12,7,8};   /* sustained working ceilings: 4032 / 2841.6 / 3052.8 MHz */
static const unsigned dv2_heat1_cap[3]={15,11,13}; /* >=72C cap: 3321.6 / 2380.8 / 2457.6 MHz */
static const int dv2_turbo_max_dc=700;        /* 70.0 C strict ceiling for brief burst */
static const int dv2_heat1_dc=720;            /* 72.0 C */
static const int dv2_heat2_dc=780;            /* 78.0 C -> dv_cool + THERMAL edge */

static const uint64_t dv2_turbo_budget_us=400000u;     /* <= 400 ms burst */
static const uint64_t dv2_turbo_cooldown_us=3000000u;  /* >= 3000 ms cooldown */

static inline unsigned
dv2_load_idx(unsigned d,unsigned busy,bool pulse,bool finger,bool prime,unsigned frames)
{
    if(d==0u){
        if(!prime && busy<4u)return dv_idle[0];
        if(pulse || busy>=75u)return dv2_sust[0]; /* 4032.0 MHz sustained; 4704/5011 gated by <=400ms burst */
        if(busy>=55u)return 13u;                  /* 3782.4 MHz */
        if(busy>=35u)return 15u;                  /* 3321.6 MHz */
        if(busy>=18u)return 18u;                  /* 2880.0 MHz */
        if(busy>=4u)return 21u;                   /* 2265.6 MHz */
        return dv_idle[0];                        /* 1363.2 MHz */
    }
    if(d==1u){
        if(pulse || busy>=75u)return dv2_sust[1]; /* 2841.6 MHz sustained; 3744 gated by <=400ms burst */
        if(busy>=55u)return 9u;                   /* 2611.2 MHz */
        if(busy>=35u)return 10u;                  /* 2553.6 MHz */
        if(busy>=18u)return 14u;                  /* 2073.6 MHz */
        if(busy>=4u || finger || frames>=2u)return 16u; /* 1804.8 MHz */
        return dv_idle[1];                        /* 1670.4 MHz */
    }
    if(pulse || busy>=75u)return dv2_sust[2];     /* 3052.8 MHz sustained; 4032 gated by <=400ms burst */
    if(busy>=55u)return 10u;                      /* 2822.4 MHz */
    if(busy>=35u)return 12u;                      /* 2611.2 MHz */
    if(busy>=18u)return 16u;                      /* 2169.6 MHz */
    if(busy>=4u || finger || frames>=2u)return 18u; /* 1939.2 MHz */
    return dv_idle[2];                            /* 1824.0 MHz */
}

#endif
