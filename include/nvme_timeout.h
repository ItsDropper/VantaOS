/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#ifndef VANTA_NVME_TIMEOUT_H
#define VANTA_NVME_TIMEOUT_H

#include <stdint.h>

#define NVME_TIMEOUT_DEFAULT_MS 500U
#define NVME_TIMEOUT_CAP_UNIT_MS 500U

/* CAP.TO bounds CSTS.RDY transitions in 500 ms units; zero maps to one unit. */
static inline uint32_t nvme_timeout_ms_from_cap(uint64_t cap)
{
    uint32_t units = (uint32_t)((cap >> 24U) & 0xFFU);
    return units ? units * NVME_TIMEOUT_CAP_UNIT_MS :
                   NVME_TIMEOUT_DEFAULT_MS;
}

/* Unsigned subtraction keeps elapsed-time checks correct across wraparound. */
static inline int nvme_timeout_expired(uint64_t start_ms, uint64_t now_ms,
                                      uint32_t timeout_ms)
{
    return timeout_ms != 0U && now_ms - start_ms >= timeout_ms;
}

#endif
