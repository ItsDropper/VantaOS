/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvx_gsp_adapter.h"

#include <string.h>

#include "nvx_gsp_platform.h"
#include "nvx_gsp_quiesce.h"
#include "nvx_resource.h"
#include "pci.h"

#ifndef NVX_GSP_ADAPTER_HOST_TEST
#include "timer.h"
#endif

#define PCI_COMMAND_OFFSET      0x04U
#define PCI_COMMAND_BUS_MASTER  (1U << 2)
#define HANDOFF_ALL_ONES        0xFFFFFFFFU
/* Queue sizes: a page-aligned size accepted by the coordinator preflight. */
#define ADAPTER_QUEUE_BYTES     (64U * 1024U)
#define ADAPTER_TIMEOUT_MS      2000U
#define ADAPTER_POLL_MS         5U
#define ADAPTER_RM_CLIENT_HANDLE  0x100U
#define ADAPTER_RM_DEVICE_HANDLE  0x101U
#define ADAPTER_RM_VASPACE_HANDLE 0x102U
#define ADAPTER_RM_DEVICE_VA_SIZE (UINT64_C(1) << 40U)
#define ADAPTER_RM_VASPACE_LIMIT  ((UINT64_C(1) << 48U) - 1U)

nvx_gsp_handoff_result_t nvx_gsp_adapter_check_handoff(
    const nvx_mmio_region_t *bar0, uint16_t pci_command,
    nvx_gsp_handoff_report_t *out)
{
    nvx_gsp_handoff_report_t local;

    if (!out)
        return NVX_GSP_HANDOFF_INVALID_ARGUMENT;
    memset(&local, 0, sizeof(local));
    local.pci_command = pci_command;

    if (!bar0 || !bar0->base || bar0->length < NVX_GA10X_BAR0_REQUIRED_BYTES) {
        local.result = NVX_GSP_HANDOFF_INVALID_ARGUMENT;
        goto done;
    }
    if (nvx_mmio_read32(bar0, NVX_GSP_FALCON_HWCFG2, &local.hwcfg2) != NVX_MMIO_OK ||
        nvx_mmio_read32(bar0, NVX_GSP_FALCON_CPUCTL, &local.cpuctl) != NVX_MMIO_OK ||
        nvx_mmio_read32(bar0, NVX_GSP_RISCV_CPUCTL, &local.riscv_cpuctl) != NVX_MMIO_OK ||
        nvx_mmio_read32(bar0, NVX_SEC2_FALCON_BASE + 0x100U, &local.sec2_cpuctl) != NVX_MMIO_OK) {
        local.result = NVX_GSP_HANDOFF_MMIO_ERROR;
        goto done;
    }
    if (local.hwcfg2 == HANDOFF_ALL_ONES || local.riscv_cpuctl == HANDOFF_ALL_ONES) {
        local.result = NVX_GSP_HANDOFF_DEVICE_LOST;
        goto done;
    }
    /* Unknown DMA owner: refuse rather than adopt an active device. */
    if (pci_command & PCI_COMMAND_BUS_MASTER) {
        local.result = NVX_GSP_HANDOFF_BUS_MASTER_ACTIVE;
        goto done;
    }
    if ((local.riscv_cpuctl & NVX_GSP_RISCV_ACTIVE) != 0U ||
        (local.cpuctl & NVX_GSP_CPUCTL_START) != 0U ||
        (local.sec2_cpuctl & NVX_GSP_CPUCTL_START) != 0U) {
        local.result = NVX_GSP_HANDOFF_FIRMWARE_ACTIVE;
        goto done;
    }
    local.result = NVX_GSP_HANDOFF_CLEAR;
done:
    *out = local;
    return local.result;
}

void nvx_gsp_adapter_capture_rm_progress(
    nvx_gsp_adapter_rm_progress_t *out,
    const nvx_gsp_rm_core_objects_t *objects)
{
    if(!out)return;
    memset(out,0,sizeof(*out));
    if(!objects)return;
    out->client_handle=objects->client_handle;
    out->device_handle=objects->device_handle;
    out->vaspace_handle=objects->vaspace_handle;
    out->client_created=objects->client_created;
    out->device_created=objects->device_created;
    out->vaspace_created=objects->vaspace_created;
    out->in_flight_stage=objects->in_flight_stage;
    memcpy(out->operation,objects->operation,sizeof(out->operation));
}

int nvx_gsp_adapter_rm_progress_complete(
    const nvx_gsp_adapter_rm_progress_t *progress)
{
    if(!progress||progress->create_status!=NVX_GSP_RMAPI_OK||
       progress->independent_rpc_validated!=1U||
       progress->client_handle==0U||progress->device_handle==0U||
       progress->vaspace_handle==0U||progress->client_created!=1U||
       progress->device_created!=1U||progress->vaspace_created!=1U||
       progress->in_flight_stage!=0U)
        return 0;
    for(unsigned i=0U;i<3U;i++) {
        if(progress->operation[i].status!=NVX_GSP_RMAPI_OK||
           progress->operation[i].remote_status!=0U||
           progress->operation[i].response_size<32U)
            return 0;
    }
    return 1;
}

#ifndef NVX_GSP_ADAPTER_HOST_TEST

/* Bounded, always-terminated copy; the freestanding kernel has no strncpy. */
static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t i = 0U;
    if (!dst || cap == 0U)
        return;
    for (; src && src[i] && i + 1U < cap; ++i)
        dst[i] = src[i];
    dst[i] = '\0';
}

static nvx_gsp_platform_session_t g_session;      /* long-lived; one per function */
static nvx_gsp_quiesce_context_t g_quiesce;
static nvx_firmware_provider_t g_provider;
static nvx_gsp_system_info_t g_facts;             /* intentionally empty */
static uint8_t g_session_live;
static nvx_gsp_adapter_progress_t g_progress;
static nvx_gsp_rm_core_objects_t g_core_objects;
static uint8_t g_rm_scratch[NVX_GSP_RMAPI_MAX_PARAMS];
static uint8_t g_rm_response[NVX_GSP_RMAPI_MAX_PARAMS];
static uint32_t g_rm_create_status;
static uint32_t g_rm_destroy_status;
static uint8_t g_rm_independent_rpc_validated;

const nvx_gsp_adapter_progress_t *nvx_gsp_adapter_progress(void)
{
    g_progress.session_live = g_session_live;
    nvx_gsp_adapter_capture_rm_progress(&g_progress.rm,&g_core_objects);
    g_progress.rm.create_status=g_rm_create_status;
    g_progress.rm.destroy_status=g_rm_destroy_status;
    g_progress.rm.independent_rpc_validated=g_rm_independent_rpc_validated;
    return &g_progress;
}

static void adapter_delay(uint32_t ms, void *ctx)
{
    (void)ctx;
    sleep_ms(ms);
}

static void say(const nvx_bringup_io_t *io, const char *s)
{
    if (io && io->text)
        io->text(s, io->context);
}

static int rm_objects_active(void)
{
    return g_core_objects.client_created||g_core_objects.device_created||
        g_core_objects.vaspace_created||g_core_objects.in_flight_stage||
        g_core_objects.in_flight_operation.handle.valid;
}

int nvx_gsp_adapter_create_core_objects(void)
{
    nvx_gsp_rmapi_status_t status;
    if(!g_session_live||!g_session.gsp_rm_initialized||
       !g_session.rpc_manager.initialized) {
        status=NVX_GSP_RMAPI_BUSY;
        goto done;
    }
    if(g_core_objects.in_flight_stage>=NVX_GSP_RM_CORE_FREE_VASPACE) {
        status=NVX_GSP_RMAPI_BUSY;
        goto done;
    }
    if(g_core_objects.in_flight_stage>=NVX_GSP_RM_CORE_CREATE_CLIENT&&
       g_core_objects.in_flight_stage<=NVX_GSP_RM_CORE_CREATE_VASPACE) {
        status=nvx_gsp_rm_resume_core_objects(&g_session.rpc_manager,
            &g_core_objects,g_rm_scratch,sizeof(g_rm_scratch),g_rm_response,
            sizeof(g_rm_response),ADAPTER_TIMEOUT_MS,ADAPTER_POLL_MS,
            adapter_delay,NULL);
    } else if(g_core_objects.client_created&&g_core_objects.device_created&&
              g_core_objects.vaspace_created) {
        status=NVX_GSP_RMAPI_OK;
    } else {
        status=nvx_gsp_rm_create_core_objects(&g_session.rpc_manager,
            ADAPTER_RM_CLIENT_HANDLE,ADAPTER_RM_DEVICE_HANDLE,
            ADAPTER_RM_VASPACE_HANDLE,0U,ADAPTER_RM_DEVICE_VA_SIZE,
            ADAPTER_RM_VASPACE_LIMIT,g_rm_scratch,sizeof(g_rm_scratch),
            g_rm_response,sizeof(g_rm_response),ADAPTER_TIMEOUT_MS,
            ADAPTER_POLL_MS,adapter_delay,NULL,&g_core_objects);
    }
done:
    g_rm_create_status=(uint32_t)status;
    if(status==NVX_GSP_RMAPI_OK&&g_core_objects.client_created&&
       g_core_objects.device_created&&g_core_objects.vaspace_created&&
       !g_core_objects.in_flight_stage)
        g_rm_independent_rpc_validated=1U;
    (void)nvx_gsp_adapter_progress();
    return status==NVX_GSP_RMAPI_OK?0:1;
}

int nvx_gsp_adapter_destroy_core_objects(void)
{
    nvx_gsp_rmapi_status_t status;
    if(!g_session_live) {
        status=NVX_GSP_RMAPI_BUSY;
        goto done;
    }
    if(!rm_objects_active()) {
        status=NVX_GSP_RMAPI_OK;
        goto done;
    }
    if(!g_session.gsp_rm_initialized||!g_session.rpc_manager.initialized) {
        status=NVX_GSP_RMAPI_BUSY;
        goto done;
    }
    if(g_core_objects.in_flight_stage>=NVX_GSP_RM_CORE_CREATE_CLIENT&&
       g_core_objects.in_flight_stage<=NVX_GSP_RM_CORE_CREATE_VASPACE) {
        status=nvx_gsp_rm_resume_core_objects(&g_session.rpc_manager,
            &g_core_objects,g_rm_scratch,sizeof(g_rm_scratch),g_rm_response,
            sizeof(g_rm_response),ADAPTER_TIMEOUT_MS,ADAPTER_POLL_MS,
            adapter_delay,NULL);
        /*
         * A definitive allocation rejection may have rolled every parent
         * object back successfully. In that case shutdown is safe to continue.
         * Any retained flag or in-flight handle still blocks quiescence.
         */
        if(status!=NVX_GSP_RMAPI_OK&&rm_objects_active())goto done;
    }
    status=nvx_gsp_rm_destroy_core_objects(&g_session.rpc_manager,
        &g_core_objects,g_rm_scratch,sizeof(g_rm_scratch),g_rm_response,
        sizeof(g_rm_response),ADAPTER_TIMEOUT_MS,ADAPTER_POLL_MS,
        adapter_delay,NULL);
done:
    g_rm_destroy_status=(uint32_t)status;
    (void)nvx_gsp_adapter_progress();
    return status==NVX_GSP_RMAPI_OK?0:1;
}

static void say_hex(const nvx_bringup_io_t *io, const char *label, uint64_t v)
{
    static const char d[] = "0123456789abcdef";
    char b[24];
    size_t n = 0U;
    int started = 0;

    b[n++] = '0';
    b[n++] = 'x';
    for (int shift = 60; shift >= 0; shift -= 4) {
        unsigned nib = (unsigned)((v >> shift) & 0xFU);
        if (nib || started || shift == 0) {
            b[n++] = d[nib];
            started = 1;
        }
    }
    b[n++] = '\n';
    b[n] = '\0';
    say(io, label);
    say(io, b);
}

static const struct pci_device *find_gpu(void)
{
    for (int i = 0, n = pci_get_device_count(); i < n; i++) {
        const struct pci_device *d = pci_get_device(i);
        if (d && nvx_match_pci_device(d))
            return d;
    }
    return NULL;
}

int nvx_gsp_adapter_start(const nvx_bringup_io_t *io, const char *firmware_version)
{
    const struct pci_device *pci;
    nvx_bar_resource_t bar0_res;
    void *mapping = NULL;
    nvx_gsp_handoff_report_t handoff;
    nvx_gsp_platform_config_t config;
    nvx_gsp_platform_status_t status;

    if (!firmware_version || !firmware_version[0]) {
        say(io, "nvx gsp: firmware version required.\n");
        return 1;
    }
    if (g_session_live) {
        say(io, "nvx gsp: a session already owns the device; run 'nvx gsp stop' first.\n");
        return 1;
    }
    if(rm_objects_active()) {
        say(io, "nvx gsp: previous RM object state is still retained; refusing a new session.\n");
        return 1;
    }
    g_core_objects=(nvx_gsp_rm_core_objects_t){0};
    memset(g_rm_scratch,0,sizeof(g_rm_scratch));
    memset(g_rm_response,0,sizeof(g_rm_response));
    g_rm_create_status=NVX_GSP_RMAPI_OK;
    g_rm_destroy_status=NVX_GSP_RMAPI_OK;
    g_rm_independent_rpc_validated=0U;
    memset(&g_progress, 0, sizeof(g_progress));
    copy_text(g_progress.firmware_version, sizeof(g_progress.firmware_version),
              firmware_version);
    if (!(pci = find_gpu())) {
        say(io, "nvx gsp: no supported RTX 3060 found on PCI.\n");
        return 1;
    }
    g_progress.pci_found = 1U;
    g_progress.pci_vendor_id = pci->vendor_id;
    g_progress.pci_device_id = pci->device_id;
    g_progress.pci_revision = pci->revision;
    say_hex(io, "nvx gsp: stage 1 PCI device id ", pci->device_id);

    if (nvx_bar_resource_read(pci, 0U, &bar0_res) != NVX_RESOURCE_OK ||
        nvx_bar_resource_validate(&bar0_res) != NVX_RESOURCE_OK) {
        say(io, "nvx gsp: stage 2 BAR0 invalid or size unknown; refusing.\n");
        return 1;
    }
    g_progress.bar_valid = 1U;
    g_progress.bar0_base = bar0_res.base;
    g_progress.bar0_size = bar0_res.size;
    say_hex(io, "nvx gsp: stage 2 BAR0 base ", bar0_res.base);
    say_hex(io, "nvx gsp: stage 2 BAR0 size ", bar0_res.size);

    /* Read-only handoff check through a temporary mapping. */
    if (nvx_bar_mmio_map(&bar0_res, &mapping) != NVX_RESOURCE_OK || !mapping) {
        say(io, "nvx gsp: stage 2 BAR0 map failed.\n");
        return 1;
    }
    {
        nvx_mmio_region_t region = { (volatile uint8_t *)mapping, (size_t)bar0_res.size };
        (void)nvx_gsp_adapter_check_handoff(
            &region, pci_read_config16(pci, PCI_COMMAND_OFFSET), &handoff);
    }
    nvx_bar_mmio_unmap(&bar0_res, mapping);
    g_progress.handoff_ran = 1U;
    g_progress.handoff = handoff;
    say_hex(io, "nvx gsp: stage 3 handoff result ", (uint64_t)handoff.result);
    say_hex(io, "nvx gsp: stage 3 pci command   ", handoff.pci_command);
    say_hex(io, "nvx gsp: stage 3 gsp hwcfg2    ", handoff.hwcfg2);
    say_hex(io, "nvx gsp: stage 3 gsp cpuctl    ", handoff.cpuctl);
    say_hex(io, "nvx gsp: stage 3 riscv cpuctl  ", handoff.riscv_cpuctl);
    say_hex(io, "nvx gsp: stage 3 sec2 cpuctl   ", handoff.sec2_cpuctl);
    if (handoff.result != NVX_GSP_HANDOFF_CLEAR) {
        say(io, "nvx gsp: device state not safe to take over; nothing was changed.\n");
        return 1;
    }

    memset(&g_session, 0, sizeof(g_session));
    memset(&g_quiesce, 0, sizeof(g_quiesce));
    memset(&g_facts, 0, sizeof(g_facts));
    g_provider = nvx_bringup_vfs_provider();

    memset(&config, 0, sizeof(config));
    config.pci_device = pci;
    config.trusted_bar0 = &bar0_res;
    config.firmware_provider = &g_provider;
    config.firmware_chip = "ga106";
    config.firmware_version = firmware_version;
    config.trusted_gpu_facts = &g_facts;
    config.command_queue_bytes = ADAPTER_QUEUE_BYTES;
    config.status_queue_bytes = ADAPTER_QUEUE_BYTES;
    config.timeout_ms = ADAPTER_TIMEOUT_MS;
    config.poll_interval_ms = ADAPTER_POLL_MS;
    config.delay_ms = adapter_delay;

    status = nvx_gsp_platform_validate_config(&config);
    if (status != NVX_GSP_PLATFORM_OK) {
        say_hex(io, "nvx gsp: stage 4 config rejected, status ", (uint64_t)status);
        return 1;
    }

    status = nvx_gsp_platform_start(&config, &g_session);
    g_progress.start_attempted = 1U;
    g_progress.coordinator_status = (uint32_t)status;
    g_progress.startup_attempted = g_session.startup_attempted;
    g_progress.bus_master_enabled = g_session.bus_master_enabled;
    if (g_session.startup_attempted) {
        const nvx_gsp_startup_result_t *r = &g_session.startup_result;
        g_progress.startup_status = (uint32_t)r->status;
        g_progress.bootstrap_status = (uint32_t)r->bootstrap_status;
        g_progress.queue_status = (uint32_t)r->queue_status;
        g_progress.gmcapi_status = (uint32_t)r->gmcapi_status;
        g_progress.booter_mailbox1 = r->booter_mailbox1;
        g_progress.gsp_init_remote_status = r->gsp_init_remote_status;
        g_progress.gsp_rm_initialized = r->gsp_rm_initialized;
        g_progress.rpc_initialized = r->rpc_initialized;
    }
    say_hex(io, "nvx gsp: stage 5 coordinator status ", (uint64_t)status);
    if (g_session.startup_attempted || g_session.bus_master_enabled)
        g_session_live = 1U;   /* hardware may own DMA: stop must prove quiescence */
    if (status != NVX_GSP_PLATFORM_OK) {
        say(io, g_session_live
            ? "nvx gsp: start failed after hardware was touched; DMA retained. Run 'nvx gsp stop'.\n"
            : "nvx gsp: start failed before hardware was touched; resources unwound.\n");
        return 1;
    }
    g_session_live = 1U;
    say(io, "nvx gsp: GSP-RM and RPC transport initialized (NOT hardware-verified until a "
            "logged run on a physical RTX 3060 exists).\n");
    return 0;
}

int nvx_gsp_adapter_stop(const nvx_bringup_io_t *io)
{
    nvx_gsp_platform_status_t status;

    if (!g_session_live) {
        say(io, "nvx gsp: no session to stop.\n");
        return 1;
    }
    g_progress.stop_attempted=1U;
    if(rm_objects_active()&&nvx_gsp_adapter_destroy_core_objects()!=0) {
        g_progress.stop_ok=0U;
        say(io, "nvx gsp: RM object release is not complete; session and DMA remain owned.\n");
        return 1;
    }
    memset(&g_quiesce, 0, sizeof(g_quiesce));
    g_quiesce.delay_ms = adapter_delay;
    g_quiesce.timeout_ms = ADAPTER_TIMEOUT_MS;
    g_quiesce.poll_interval_ms = ADAPTER_POLL_MS;

    status = nvx_gsp_platform_shutdown(&g_session, nvx_gsp_ga10x_quiesce, &g_quiesce);
    g_progress.shutdown_status = (uint32_t)status;
    g_progress.quiesce_gsp = g_quiesce.gsp;
    g_progress.quiesce_sec2 = g_quiesce.sec2;
    say_hex(io, "nvx gsp: gsp quiesce result  ", (uint64_t)g_quiesce.gsp.result);
    say_hex(io, "nvx gsp: sec2 quiesce result ", (uint64_t)g_quiesce.sec2.result);
    say_hex(io, "nvx gsp: shutdown status     ", (uint64_t)status);
    if (status != NVX_GSP_PLATFORM_OK) {
        say(io, "nvx gsp: quiescence not proven; DMA memory retained.\n");
        return 1;
    }
    g_session_live = 0U;
    g_progress.stop_ok = 1U;
    say(io, "nvx gsp: SEC2/GSP quiesced and resources reclaimed.\n");
    return 0;
}

#endif /* NVX_GSP_ADAPTER_HOST_TEST */
