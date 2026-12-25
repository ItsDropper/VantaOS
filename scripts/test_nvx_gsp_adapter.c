/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
/* HOST TEST, synthetic MMIO and adapter-owned RM progress snapshots. */
#include "nvx_gsp_adapter.h"

#include <assert.h>
#include <string.h>

static uint8_t bar[NVX_GA10X_BAR0_REQUIRED_BYTES] __attribute__((aligned(4)));
static void put32(size_t o, uint32_t v) { memcpy(bar + o, &v, 4); }
static nvx_mmio_region_t region(void) { nvx_mmio_region_t r = { bar, sizeof(bar) }; return r; }

int main(void)
{
    nvx_gsp_handoff_report_t rep;
    nvx_mmio_region_t r = region();

    memset(bar, 0, sizeof(bar));
    assert(nvx_gsp_adapter_check_handoff(&r, 0x0002U, &rep) == NVX_GSP_HANDOFF_CLEAR);
    assert(rep.pci_command == 0x0002U);

    /* Bus mastering already on: unknown DMA owner. */
    assert(nvx_gsp_adapter_check_handoff(&r, 0x0002U | 0x0004U, &rep) ==
           NVX_GSP_HANDOFF_BUS_MASTER_ACTIVE);
    assert(rep.result == NVX_GSP_HANDOFF_BUS_MASTER_ACTIVE);

    /* GSP RISC-V already running. */
    put32(NVX_GSP_RISCV_CPUCTL, NVX_GSP_RISCV_ACTIVE);
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, &rep) == NVX_GSP_HANDOFF_FIRMWARE_ACTIVE);
    assert(rep.riscv_cpuctl == NVX_GSP_RISCV_ACTIVE);
    put32(NVX_GSP_RISCV_CPUCTL, 0U);

    /* Falcon / SEC2 start bits. */
    put32(NVX_GSP_FALCON_CPUCTL, NVX_GSP_CPUCTL_START);
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, &rep) == NVX_GSP_HANDOFF_FIRMWARE_ACTIVE);
    put32(NVX_GSP_FALCON_CPUCTL, 0U);
    put32(NVX_SEC2_FALCON_BASE + 0x100U, NVX_GSP_CPUCTL_START);
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, &rep) == NVX_GSP_HANDOFF_FIRMWARE_ACTIVE);
    put32(NVX_SEC2_FALCON_BASE + 0x100U, 0U);

    /* Device lost. */
    put32(NVX_GSP_FALCON_HWCFG2, 0xFFFFFFFFU);
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, &rep) == NVX_GSP_HANDOFF_DEVICE_LOST);
    put32(NVX_GSP_FALCON_HWCFG2, 0U);

    /* Argument validation; output always written when provided. */
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, 0) == NVX_GSP_HANDOFF_INVALID_ARGUMENT);
    assert(nvx_gsp_adapter_check_handoff(0, 0U, &rep) == NVX_GSP_HANDOFF_INVALID_ARGUMENT);
    r.length = 64U;
    assert(nvx_gsp_adapter_check_handoff(&r, 0U, &rep) == NVX_GSP_HANDOFF_INVALID_ARGUMENT);

    /* Progress snapshots expose stable RM evidence, never the live RPC handle. */
    {
        nvx_gsp_rm_core_objects_t objects={0};
        nvx_gsp_adapter_rm_progress_t progress={0};
        objects.client_handle=0x100U;
        objects.device_handle=0x101U;
        objects.vaspace_handle=0x102U;
        objects.client_created=1U;
        objects.in_flight_stage=NVX_GSP_RM_CORE_CREATE_DEVICE;
        objects.in_flight_operation.handle.valid=1U;
        objects.operation[0].status=NVX_GSP_RMAPI_OK;
        objects.operation[0].remote_status=0U;
        objects.operation[0].response_size=152U;
        objects.operation[1].status=NVX_GSP_RMAPI_TIMEOUT;
        objects.operation[1].remote_status=UINT32_MAX;
        nvx_gsp_adapter_capture_rm_progress(&progress,&objects);
        assert(progress.client_handle==0x100U);
        assert(progress.device_handle==0x101U);
        assert(progress.vaspace_handle==0x102U);
        assert(progress.client_created==1U&&!progress.device_created&&
               !progress.vaspace_created);
        assert(progress.in_flight_stage==NVX_GSP_RM_CORE_CREATE_DEVICE);
        assert(progress.operation[0].status==NVX_GSP_RMAPI_OK);
        assert(progress.operation[0].remote_status==0U);
        assert(progress.operation[0].response_size==152U);
        assert(progress.operation[1].status==NVX_GSP_RMAPI_TIMEOUT);
        assert(progress.operation[1].remote_status==UINT32_MAX);
        nvx_gsp_adapter_capture_rm_progress(&progress,NULL);
        assert(progress.client_handle==0U&&progress.in_flight_stage==0U);

        progress.create_status=NVX_GSP_RMAPI_OK;
        progress.independent_rpc_validated=1U;
        progress.client_handle=0x100U;
        progress.device_handle=0x101U;
        progress.vaspace_handle=0x102U;
        progress.client_created=1U;
        progress.device_created=1U;
        progress.vaspace_created=1U;
        for(unsigned i=0U;i<3U;i++) {
            progress.operation[i].status=NVX_GSP_RMAPI_OK;
            progress.operation[i].remote_status=0U;
            progress.operation[i].response_size=32U;
        }
        assert(nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.operation[1].remote_status=0x17U;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.operation[1].remote_status=0U;
        progress.operation[1].response_size=31U;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.operation[1].response_size=32U;
        progress.in_flight_stage=NVX_GSP_RM_CORE_CREATE_DEVICE;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.in_flight_stage=0U;
        progress.device_created=0U;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.device_created=1U;
        progress.independent_rpc_validated=0U;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
        progress.independent_rpc_validated=1U;
        progress.create_status=NVX_GSP_RMAPI_TIMEOUT;
        assert(!nvx_gsp_adapter_rm_progress_complete(&progress));
    }
    return 0;
}
