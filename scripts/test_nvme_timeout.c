/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvme_timeout.h"

#include <assert.h>
#include <stdint.h>

int main(void)
{
    assert(nvme_timeout_ms_from_cap(0U) == 5000U);
    assert(nvme_timeout_ms_from_cap(1ULL << 24U) == 500U);
    assert(nvme_timeout_ms_from_cap(10ULL << 24U) == 5000U);
    assert(nvme_timeout_ms_from_cap(255ULL << 24U) == 127500U);

    assert(!nvme_timeout_expired(100U, 599U, 500U));
    assert(nvme_timeout_expired(100U, 600U, 500U));
    assert(!nvme_timeout_expired(100U, 1000U, 0U));

    /* Monotonic unsigned subtraction must remain correct over uint64 wrap. */
    assert(!nvme_timeout_expired(UINT64_MAX - 100U, 398U, 500U));
    assert(nvme_timeout_expired(UINT64_MAX - 100U, 399U, 500U));
    return 0;
}
