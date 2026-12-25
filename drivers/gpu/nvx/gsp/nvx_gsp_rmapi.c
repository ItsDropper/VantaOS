/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvx_gsp_rmapi.h"
#include "nvx_gsp_ring.h"

#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

#define ALLOC_HEADER_BYTES 32U
#define CONTROL_HEADER_BYTES 40U
#define FREE_HEADER_BYTES 16U

_Static_assert(sizeof(nvx_gsp_map_memory_dma_t) == 56U,
    "NVOS46 input fields must match the public 64-bit ABI");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, offset) == 16U,
    "NVOS46.offset ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, length) == 24U,
    "NVOS46.length ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, flags) == 32U,
    "NVOS46.flags ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, dma_offset) == 48U,
    "NVOS46.length ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, flags2) == 36U,
    "NVOS46.flags2 ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, kind_override) == 40U,
    "NVOS46.kindOverride ABI mismatch");
_Static_assert(offsetof(nvx_gsp_map_memory_dma_t, dma_offset) == 48U,
    "NVOS46.dmaOffset ABI mismatch");
_Static_assert(sizeof(nvx_gsp_unmap_memory_dma_t) == 40U,
    "NVOS47 input fields must match the public 64-bit ABI");
_Static_assert(offsetof(nvx_gsp_unmap_memory_dma_t, flags) == 16U,
    "NVOS47.flags ABI mismatch");
_Static_assert(offsetof(nvx_gsp_unmap_memory_dma_t, dma_offset) == 24U,
    "NVOS47.dmaOffset ABI mismatch");
_Static_assert(offsetof(nvx_gsp_unmap_memory_dma_t, size) == 32U,
    "NVOS47.size ABI mismatch");

static void put32(uint8_t *p, uint32_t v)
{
    p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8U);
    p[2]=(uint8_t)(v>>16U); p[3]=(uint8_t)(v>>24U);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8U) |
           ((uint32_t)p[2]<<16U) | ((uint32_t)p[3]<<24U);
}

static int add_size(size_t a, size_t b, size_t *out)
{
    if (a>SIZE_MAX-b) return 0;
    *out=a+b;
    return 1;
}

static int overlaps(const void *a,size_t an,const void *b,size_t bn)
{
    uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
    if(!an||!bn)return 0;
    if(!a||!b||x>UINTPTR_MAX-an||y>UINTPTR_MAX-bn)return 1;
    return x<y+bn&&y<x+an;
}

static nvx_gsp_rmapi_status_t submit(
    nvx_gsp_rpc_manager_t *manager,uint32_t function,
    const void *request,size_t request_size,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    size_t minimum_response,nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rpc_handle_t handle={0};
    nvx_gsp_rpc_status_t status;
    if(!manager||!request||!request_size||!scratch||!out||
       !response||response_capacity<minimum_response||
       overlaps(out,sizeof(*out),manager,sizeof(*manager))||
       overlaps(out,sizeof(*out),request,request_size)||
       overlaps(out,sizeof(*out),scratch,scratch_size)||
       overlaps(out,sizeof(*out),response,response_capacity)||
       overlaps(scratch,scratch_size,response,response_capacity))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    *out=(nvx_gsp_rmapi_result_t){0};
    out->remote_status=UINT32_MAX;
    status=nvx_gsp_rpc_submit(manager,NVX_GSP_RPC_HEADER_VERSION_R535,
        NVX_GSP_RPC_SIGNATURE_R535,function,function,request,request_size,
        scratch,scratch_size,response,response_capacity,&handle);
    if(status!=NVX_GSP_RPC_OK) return NVX_GSP_RMAPI_RPC_ERROR;
    out->handle=handle;
    out->function=function;
    return NVX_GSP_RMAPI_OK;
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_alloc_submit(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t parent,
    uint32_t object,uint32_t class_id,uint32_t flags,
    const void *params,size_t params_size,void *scratch,size_t scratch_size,
    void *response,size_t response_capacity,nvx_gsp_rmapi_result_t *out)
{
    uint8_t request[ALLOC_HEADER_BYTES+NVX_GSP_RMAPI_MAX_PARAMS];
    size_t bytes;
    if((params_size&&!params)||params_size>NVX_GSP_RMAPI_MAX_PARAMS||
       !add_size(ALLOC_HEADER_BYTES,params_size,&bytes))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    memset(request,0,bytes);
    put32(request+0U,client);put32(request+4U,parent);
    put32(request+8U,object);put32(request+12U,class_id);
    put32(request+16U,0U);put32(request+20U,(uint32_t)params_size);
    put32(request+24U,flags);
    if(params_size)memcpy(request+ALLOC_HEADER_BYTES,params,params_size);
    return submit(manager,NVX_GSP_RPC_FN_RM_ALLOC,request,bytes,scratch,
        scratch_size,response,response_capacity,ALLOC_HEADER_BYTES,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_control_submit(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t object,
    uint32_t command,uint32_t rpc_flags,uint32_t ctrl_flags,
    uint32_t access_right,const void *params,size_t params_size,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    nvx_gsp_rmapi_result_t *out)
{
    uint8_t request[CONTROL_HEADER_BYTES+NVX_GSP_RMAPI_MAX_PARAMS];
    size_t bytes;
    if((params_size&&!params)||params_size>NVX_GSP_RMAPI_MAX_PARAMS||
       !add_size(CONTROL_HEADER_BYTES,params_size,&bytes))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    memset(request,0,bytes);
    put32(request+0U,client);put32(request+4U,object);
    put32(request+8U,command);put32(request+12U,0U);
    put32(request+16U,(uint32_t)params_size);put32(request+20U,rpc_flags);
    put32(request+24U,ctrl_flags);put32(request+28U,access_right);
    /* bytes [32,40) are the ABI's 64-bit reserved field and stay zero. */
    if(params_size)memcpy(request+CONTROL_HEADER_BYTES,params,params_size);
    return submit(manager,NVX_GSP_RPC_FN_RM_CONTROL,request,bytes,scratch,
        scratch_size,response,response_capacity,CONTROL_HEADER_BYTES,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_free_submit(
    nvx_gsp_rpc_manager_t *manager,uint32_t root,uint32_t parent,
    uint32_t object,void *scratch,size_t scratch_size,void *response,
    size_t response_capacity,nvx_gsp_rmapi_result_t *out)
{
    uint8_t request[FREE_HEADER_BYTES]={0};
    put32(request+0U,root);put32(request+4U,parent);
    put32(request+8U,object);put32(request+12U,0U);
    return submit(manager,NVX_GSP_RPC_FN_FREE,request,sizeof(request),scratch,
        scratch_size,response,response_capacity,FREE_HEADER_BYTES,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rmapi_wait(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rmapi_result_t *operation,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    uint32_t elapsed=0U;
    if(!manager||!operation||!operation->handle.valid||!scratch||!response||
       !timeout_ms||!poll_interval_ms||!delay_ms||
       overlaps(operation,sizeof(*operation),manager,sizeof(*manager))||
       overlaps(operation,sizeof(*operation),scratch,scratch_size)||
       overlaps(operation,sizeof(*operation),response,response_capacity)||
       overlaps(manager,sizeof(*manager),scratch,scratch_size)||
       overlaps(scratch,scratch_size,response,response_capacity))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    operation->remote_status=UINT32_MAX;
    for(;;) {
        nvx_gsp_rpc_view_t unmatched={0};
        nvx_gsp_rpc_result_t result={0};
        nvx_gsp_rpc_status_t pumped=nvx_gsp_rpc_pump(
            manager,scratch,scratch_size,&unmatched);
        nvx_gsp_rpc_status_t queried=nvx_gsp_rpc_query(
            manager,&operation->handle,&result);
        if(queried==NVX_GSP_RPC_COMPLETE) {
            uint32_t remote_status=UINT32_MAX;
            nvx_gsp_rmapi_status_t decoded;
            operation->response_size=result.response_size;
            operation->remote_status=UINT32_MAX;
            decoded=nvx_gsp_rmapi_decode_status(operation,response,
                result.response_size,&remote_status);
            operation->remote_status=remote_status;
            return decoded;
        }
        if(queried==NVX_GSP_RPC_FAILED||queried==NVX_GSP_RPC_DEVICE_LOST)
            return NVX_GSP_RMAPI_RPC_ERROR;
        if(queried==NVX_GSP_RPC_FUNCTION_MISMATCH||
           queried==NVX_GSP_RPC_RESPONSE_TOO_LARGE||
           queried==NVX_GSP_RPC_STALE_HANDLE)
            return NVX_GSP_RMAPI_MALFORMED_RESPONSE;
        if(pumped==NVX_GSP_RPC_TRANSPORT_ERROR||
           pumped==NVX_GSP_RPC_NOT_INITIALIZED)
            return NVX_GSP_RMAPI_RPC_ERROR;
        if(elapsed>=timeout_ms)return NVX_GSP_RMAPI_TIMEOUT;
        uint32_t wait=poll_interval_ms;
        if(wait>timeout_ms-elapsed)wait=timeout_ms-elapsed;
        delay_ms(wait,delay_context);
        elapsed+=wait;
    }
}

static void put64(uint8_t *p,uint64_t v)
{
    put32(p,(uint32_t)v);put32(p+4U,(uint32_t)(v>>32U));
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_map_memory_dma_submit(
    nvx_gsp_rpc_manager_t *manager,const nvx_gsp_map_memory_dma_t *m,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    nvx_gsp_rmapi_result_t *out)
{
    uint8_t request[NVX_GSP_RM_MAP_MEMORY_DMA_REQUEST_BYTES]={0};
    if(!m)return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    /* NVOS46_PARAMETERS: offsets follow the public 64-bit-aligned ABI. */
    put32(request+0U,m->client);put32(request+4U,m->device);
    put32(request+8U,m->dma);put32(request+12U,m->memory);
    put64(request+16U,m->offset);put64(request+24U,m->length);
    put32(request+32U,m->flags);put32(request+36U,m->flags2);
    put32(request+40U,m->kind_override);put64(request+48U,m->dma_offset);
    return submit(manager,NVX_GSP_RPC_FN_MAP_MEMORY_DMA,request,sizeof(request),
        scratch,scratch_size,response,response_capacity,
        NVX_GSP_RM_MAP_MEMORY_DMA_RESPONSE_BYTES,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_unmap_memory_dma_submit(
    nvx_gsp_rpc_manager_t *manager,const nvx_gsp_unmap_memory_dma_t *m,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    nvx_gsp_rmapi_result_t *out)
{
    uint8_t request[NVX_GSP_RM_UNMAP_MEMORY_DMA_REQUEST_BYTES]={0};
    if(!m)return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    /* NVOS47_PARAMETERS includes alignment before dmaOffset and size. */
    put32(request+0U,m->client);put32(request+4U,m->device);
    put32(request+8U,m->dma);put32(request+12U,m->memory);
    put32(request+16U,m->flags);put64(request+24U,m->dma_offset);
    put64(request+32U,m->size);
    return submit(manager,NVX_GSP_RPC_FN_UNMAP_MEMORY_DMA,request,sizeof(request),
        scratch,scratch_size,response,response_capacity,
        NVX_GSP_RM_UNMAP_MEMORY_DMA_RESPONSE_BYTES,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_map_memory_dma_result(
    const nvx_gsp_rmapi_result_t *operation,const void *response,
    size_t response_size,uint64_t *out_dma_offset)
{
    const uint8_t *p=(const uint8_t *)response;
    uint32_t status;
    nvx_gsp_rmapi_status_t decoded;
    if(!operation||!response||!out_dma_offset||
       operation->function!=NVX_GSP_RPC_FN_MAP_MEMORY_DMA||
       overlaps(out_dma_offset,sizeof(*out_dma_offset),operation,
                sizeof(*operation))||
       overlaps(out_dma_offset,sizeof(*out_dma_offset),response,response_size))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    *out_dma_offset=0U;
    if(response_size<NVX_GSP_RM_MAP_MEMORY_DMA_RESPONSE_BYTES)
            return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
    decoded=nvx_gsp_rmapi_decode_status(operation,response,response_size,&status);
    if(decoded!=NVX_GSP_RMAPI_OK)return decoded;
    *out_dma_offset=(uint64_t)get32(p+NVX_GSP_RM_MAP_MEMORY_DMA_OFFSET_OFFSET)|
        ((uint64_t)get32(p+NVX_GSP_RM_MAP_MEMORY_DMA_OFFSET_OFFSET+4U)<<32U);
    return NVX_GSP_RMAPI_OK;
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_map_memory_dma_sync(
    nvx_gsp_rpc_manager_t *manager,const nvx_gsp_map_memory_dma_t *mapping,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    uint64_t *out_dma_offset,nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rmapi_status_t s;
    if(out_dma_offset)*out_dma_offset=0U;
    if(!out_dma_offset||!out)return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    s=nvx_gsp_rm_map_memory_dma_submit(manager,mapping,scratch,scratch_size,
        response,response_capacity,out);
    if(s!=NVX_GSP_RMAPI_OK)return s;
    s=nvx_gsp_rmapi_wait(manager,out,scratch,scratch_size,response,
        response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
    if(s!=NVX_GSP_RMAPI_OK&&s!=NVX_GSP_RMAPI_REMOTE_ERROR)
        return s; /* ambiguous outcome: preserve the caller's live handle */
    if(out->handle.valid&&
       nvx_gsp_rpc_release(manager,&out->handle)!=NVX_GSP_RPC_OK)
        return NVX_GSP_RMAPI_RPC_ERROR;
    if(s!=NVX_GSP_RMAPI_OK)return s;
    return nvx_gsp_rm_map_memory_dma_result(out,response,out->response_size,
                                             out_dma_offset);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_unmap_memory_dma_sync(
    nvx_gsp_rpc_manager_t *manager,const nvx_gsp_unmap_memory_dma_t *mapping,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rmapi_status_t s;
    if(!out)return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    s=nvx_gsp_rm_unmap_memory_dma_submit(manager,mapping,scratch,scratch_size,
        response,response_capacity,out);
    if(s!=NVX_GSP_RMAPI_OK)return s;
    s=nvx_gsp_rmapi_wait(manager,out,scratch,scratch_size,response,
        response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
    if(s==NVX_GSP_RMAPI_OK||s==NVX_GSP_RMAPI_REMOTE_ERROR) {
        if(out->handle.valid&&
           nvx_gsp_rpc_release(manager,&out->handle)!=NVX_GSP_RPC_OK)
            return NVX_GSP_RMAPI_RPC_ERROR;
    }
    return s;
}


static void record_core_operation(nvx_gsp_rm_core_objects_t *objects,
    uint8_t stage,nvx_gsp_rmapi_status_t status,
    const nvx_gsp_rmapi_result_t *operation)
{
    nvx_gsp_rm_core_operation_record_t *record;
    if(!objects||!operation||stage<NVX_GSP_RM_CORE_CREATE_CLIENT||
       stage>NVX_GSP_RM_CORE_FREE_CLIENT)
        return;
    record=&objects->operation[stage-1U];
    record->status=(uint32_t)status;
    record->remote_status=operation->remote_status;
    record->response_size=operation->response_size>UINT32_MAX?
        UINT32_MAX:(uint32_t)operation->response_size;
}

static void clear_core_in_flight(nvx_gsp_rm_core_objects_t *objects)
{
    if(!objects)return;
    objects->in_flight_stage=0U;
    objects->in_flight_operation=(nvx_gsp_rmapi_result_t){0};
}

static void mark_core_created(nvx_gsp_rm_core_objects_t *objects,uint8_t stage)
{
    if(stage==NVX_GSP_RM_CORE_CREATE_CLIENT)objects->client_created=1U;
    else if(stage==NVX_GSP_RM_CORE_CREATE_DEVICE)objects->device_created=1U;
    else if(stage==NVX_GSP_RM_CORE_CREATE_VASPACE)objects->vaspace_created=1U;
}

static void mark_core_freed(nvx_gsp_rm_core_objects_t *objects,uint8_t stage)
{
    if(stage==NVX_GSP_RM_CORE_FREE_VASPACE)objects->vaspace_created=0U;
    else if(stage==NVX_GSP_RM_CORE_FREE_DEVICE)objects->device_created=0U;
    else if(stage==NVX_GSP_RM_CORE_FREE_CLIENT)objects->client_created=0U;
}

static nvx_gsp_rmapi_status_t wait_core_operation(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    uint8_t stage;
    nvx_gsp_rmapi_status_t status;
    if(!manager||!objects||!objects->in_flight_stage||
       !objects->in_flight_operation.handle.valid)
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    stage=objects->in_flight_stage;
    if((stage<=NVX_GSP_RM_CORE_CREATE_VASPACE&&
        objects->in_flight_operation.function!=NVX_GSP_RPC_FN_RM_ALLOC)||
       (stage>=NVX_GSP_RM_CORE_FREE_VASPACE&&
        objects->in_flight_operation.function!=NVX_GSP_RPC_FN_FREE))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    status=nvx_gsp_rmapi_wait(manager,&objects->in_flight_operation,
        scratch,scratch_size,response,response_capacity,timeout_ms,
        poll_interval_ms,delay_ms,delay_context);
    record_core_operation(objects,stage,status,&objects->in_flight_operation);

    /*
     * A decoded success or remote RM rejection is terminal. Transport loss,
     * malformed replies and timeouts retain the handle and stage: callers
     * must resume the same operation or quiesce the GSP before reuse.
     */
    if(status!=NVX_GSP_RMAPI_OK&&status!=NVX_GSP_RMAPI_REMOTE_ERROR)
        return status;
    if(nvx_gsp_rpc_release(manager,&objects->in_flight_operation.handle)!=
       NVX_GSP_RPC_OK)
        return NVX_GSP_RMAPI_RPC_ERROR;
    clear_core_in_flight(objects);
    return status;
}

static nvx_gsp_rmapi_status_t submit_core_allocation(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    uint8_t stage,uint32_t client,uint32_t parent,uint32_t object,
    uint32_t class_id,const void *params,size_t params_size,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    nvx_gsp_rmapi_result_t operation={0};
    nvx_gsp_rmapi_status_t status=nvx_gsp_rm_alloc_sync(manager,client,parent,
        object,class_id,0U,params,params_size,scratch,scratch_size,response,
        response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context,
        &operation);
    record_core_operation(objects,stage,status,&operation);
    if(operation.handle.valid) {
        objects->in_flight_stage=stage;
        objects->in_flight_operation=operation;
        return status;
    }
    if(status==NVX_GSP_RMAPI_OK)
        mark_core_created(objects,stage);
    return status;
}

static nvx_gsp_rmapi_status_t submit_core_free(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    uint8_t stage,uint32_t root,uint32_t parent,uint32_t object,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    nvx_gsp_rmapi_result_t operation={0};
    nvx_gsp_rmapi_status_t status=nvx_gsp_rm_free_sync(manager,root,parent,
        object,scratch,scratch_size,response,response_capacity,timeout_ms,
        poll_interval_ms,delay_ms,delay_context,&operation);
    record_core_operation(objects,stage,status,&operation);
    if(operation.handle.valid) {
        objects->in_flight_stage=stage;
        objects->in_flight_operation=operation;
        return status;
    }
    if(status==NVX_GSP_RMAPI_OK)
        mark_core_freed(objects,stage);
    return status;
}

static nvx_gsp_rmapi_status_t continue_core_allocations(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    uint8_t params[120]={0};
    nvx_gsp_rmapi_status_t status,cleanup;

    if(!objects->client_created) {
        /*
         * NV0000_ALLOC_PARAMETERS from the public R535 SDK: hClient, processID,
         * 100-byte processName, and aligned pOsPidInfo. The pointer stays NULL.
         */
        put32(params,objects->client_handle);
        memcpy(params+8U,"VantaOS",7U);
        status=submit_core_allocation(manager,objects,
            NVX_GSP_RM_CORE_CREATE_CLIENT,0U,0U,objects->client_handle,
            NVX_GSP_RM_CLASS_ROOT,params,120U,scratch,scratch_size,response,
            response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK)return status;
    }

    if(!objects->device_created) {
        /*
         * NV0080_ALLOC_PARAMETERS is 56 bytes in the public R535 ABI:
         * deviceId, hClientShare, hTargetClient, hTargetDevice, flags,
         * vaSpaceSize, vaStartInternal, vaLimitInternal, vaMode.
         */
        memset(params,0,sizeof(params));
        put32(params+16U,objects->device_flags);
        put64(params+24U,objects->device_va_space_size);
        status=submit_core_allocation(manager,objects,
            NVX_GSP_RM_CORE_CREATE_DEVICE,objects->client_handle,
            objects->client_handle,objects->device_handle,
            NVX_GSP_RM_CLASS_DEVICE_0,params,56U,scratch,scratch_size,response,
            response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK) {
            if(objects->in_flight_stage)return status;
            cleanup=nvx_gsp_rm_destroy_core_objects(manager,objects,scratch,
                scratch_size,response,response_capacity,timeout_ms,
                poll_interval_ms,delay_ms,delay_context);
            return cleanup==NVX_GSP_RMAPI_OK?status:NVX_GSP_RMAPI_CLEANUP_FAILED;
        }
    }

    if(!objects->vaspace_created) {
        /*
         * NV_MEMORY_VIRTUAL_ALLOCATION_PARAMS is 24 bytes: offset, limit,
         * hVASpace. Use offset 0 and NV01_NULL_OBJECT as the parent address space.
         */
        memset(params,0,sizeof(params));
        put64(params+8U,objects->vaspace_limit);
        put32(params+16U,0U);
        status=submit_core_allocation(manager,objects,
            NVX_GSP_RM_CORE_CREATE_VASPACE,objects->client_handle,
            objects->device_handle,objects->vaspace_handle,
            NVX_GSP_RM_CLASS_MEMORY_VIRTUAL,params,24U,scratch,scratch_size,
            response,response_capacity,timeout_ms,poll_interval_ms,delay_ms,
            delay_context);
        if(status!=NVX_GSP_RMAPI_OK) {
            if(objects->in_flight_stage)return status;
            cleanup=nvx_gsp_rm_destroy_core_objects(manager,objects,scratch,
                scratch_size,response,response_capacity,timeout_ms,
                poll_interval_ms,delay_ms,delay_context);
            return cleanup==NVX_GSP_RMAPI_OK?status:NVX_GSP_RMAPI_CLEANUP_FAILED;
        }
    }
    return NVX_GSP_RMAPI_OK;
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_create_core_objects(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t device,
    uint32_t vaspace,uint32_t device_flags,uint64_t device_va_size,
    uint64_t vaspace_limit,void *scratch,size_t scratch_size,void *response,
    size_t response_capacity,uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rm_core_objects_t *out)
{
    if(!out||!manager||!client||!device||!vaspace||client==device||
       client==vaspace||device==vaspace||!scratch||!response||
       response_capacity<ALLOC_HEADER_BYTES||!timeout_ms||!poll_interval_ms||
       !delay_ms||
       overlaps(out,sizeof(*out),manager,sizeof(*manager))||
       overlaps(out,sizeof(*out),scratch,scratch_size)||
       overlaps(out,sizeof(*out),response,response_capacity))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    if(out->client_created||out->device_created||out->vaspace_created||
       out->in_flight_stage||out->in_flight_operation.handle.valid)
        return NVX_GSP_RMAPI_BUSY;
    *out=(nvx_gsp_rm_core_objects_t){0};
    out->client_handle=client;
    out->device_handle=device;
    out->vaspace_handle=vaspace;
    out->device_flags=device_flags;
    out->device_va_space_size=device_va_size;
    out->vaspace_limit=vaspace_limit;
    for(size_t i=0U;i<6U;i++)
        out->operation[i].remote_status=UINT32_MAX;
    return continue_core_allocations(manager,out,scratch,scratch_size,response,
        response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_resume_core_objects(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    uint8_t stage;
    nvx_gsp_rmapi_status_t status,cleanup;
    if(!manager||!objects||!scratch||!response||!timeout_ms||
       !poll_interval_ms||!delay_ms||
       overlaps(objects,sizeof(*objects),scratch,scratch_size)||
       overlaps(objects,sizeof(*objects),response,response_capacity))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    stage=objects->in_flight_stage;
    if(stage<NVX_GSP_RM_CORE_CREATE_CLIENT||
       stage>NVX_GSP_RM_CORE_CREATE_VASPACE||
       !objects->in_flight_operation.handle.valid)
        return NVX_GSP_RMAPI_BUSY;
    status=wait_core_operation(manager,objects,scratch,scratch_size,response,
        response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
    if(status==NVX_GSP_RMAPI_TIMEOUT||
       (status!=NVX_GSP_RMAPI_OK&&status!=NVX_GSP_RMAPI_REMOTE_ERROR))
        return status;
    if(status==NVX_GSP_RMAPI_REMOTE_ERROR) {
        cleanup=nvx_gsp_rm_destroy_core_objects(manager,objects,scratch,
            scratch_size,response,response_capacity,timeout_ms,poll_interval_ms,
            delay_ms,delay_context);
        return cleanup==NVX_GSP_RMAPI_OK?status:NVX_GSP_RMAPI_CLEANUP_FAILED;
    }
    mark_core_created(objects,stage);
    return continue_core_allocations(manager,objects,scratch,scratch_size,
        response,response_capacity,timeout_ms,poll_interval_ms,delay_ms,
        delay_context);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_destroy_core_objects(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rm_core_objects_t *objects,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    nvx_gsp_rmapi_status_t status;
    uint8_t stage;
    if(!manager||!objects||!scratch||!response||!timeout_ms||
       !poll_interval_ms||!delay_ms||
       overlaps(objects,sizeof(*objects),scratch,scratch_size)||
       overlaps(objects,sizeof(*objects),response,response_capacity))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;

    if(objects->in_flight_stage>=NVX_GSP_RM_CORE_CREATE_CLIENT&&
       objects->in_flight_stage<=NVX_GSP_RM_CORE_CREATE_VASPACE)
        return NVX_GSP_RMAPI_BUSY;
    if(objects->in_flight_stage) {
        stage=objects->in_flight_stage;
        if(stage<NVX_GSP_RM_CORE_FREE_VASPACE||
           stage>NVX_GSP_RM_CORE_FREE_CLIENT||
           !objects->in_flight_operation.handle.valid)
            return NVX_GSP_RMAPI_BUSY;
        status=wait_core_operation(manager,objects,scratch,scratch_size,
            response,response_capacity,timeout_ms,poll_interval_ms,
            delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK)return status;
        mark_core_freed(objects,stage);
    }

    if(objects->vaspace_created) {
        status=submit_core_free(manager,objects,NVX_GSP_RM_CORE_FREE_VASPACE,
            objects->client_handle,objects->device_handle,
            objects->vaspace_handle,scratch,scratch_size,response,
            response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK)return status;
    }
    if(objects->device_created) {
        status=submit_core_free(manager,objects,NVX_GSP_RM_CORE_FREE_DEVICE,
            objects->client_handle,objects->client_handle,
            objects->device_handle,scratch,scratch_size,response,
            response_capacity,timeout_ms,poll_interval_ms,delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK)return status;
    }
    if(objects->client_created) {
        status=submit_core_free(manager,objects,NVX_GSP_RM_CORE_FREE_CLIENT,
            objects->client_handle,0U,objects->client_handle,scratch,
            scratch_size,response,response_capacity,timeout_ms,
            poll_interval_ms,delay_ms,delay_context);
        if(status!=NVX_GSP_RMAPI_OK)return status;
    }
    return NVX_GSP_RMAPI_OK;
}

static nvx_gsp_rmapi_status_t finish_sync(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rmapi_result_t *out,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context)
{
    nvx_gsp_rmapi_status_t status=nvx_gsp_rmapi_wait(manager,out,scratch,
        scratch_size,response,response_capacity,timeout_ms,poll_interval_ms,
        delay_ms,delay_context);
    /*
     * Release succeeds only after completion; on timeout it is deliberately
     * not attempted because an in-flight reply can still arrive later.
     */
    /*
     * Only a decoded success or remote RM rejection has a known outcome.
     * Keep the RPC handle for timeout, transport/device loss, or malformed
     * replies so the caller can resume or quarantine the uncertain operation.
     */
    if((status==NVX_GSP_RMAPI_OK||status==NVX_GSP_RMAPI_REMOTE_ERROR)&&
       out->handle.valid) {
        if(nvx_gsp_rpc_release(manager,&out->handle)!=NVX_GSP_RPC_OK)
            return NVX_GSP_RMAPI_RPC_ERROR;
    }
    return status;
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_alloc_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t parent,
    uint32_t object,uint32_t class_id,uint32_t flags,const void *params,
    size_t params_size,void *scratch,size_t scratch_size,void *response,
    size_t response_capacity,uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rmapi_status_t s=nvx_gsp_rm_alloc_submit(manager,client,parent,
        object,class_id,flags,params,params_size,scratch,scratch_size,
        response,response_capacity,out);
    return s==NVX_GSP_RMAPI_OK?finish_sync(manager,out,scratch,scratch_size,
        response,response_capacity,timeout_ms,poll_interval_ms,delay_ms,
        delay_context):s;
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_control_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t object,
    uint32_t command,uint32_t rpc_flags,uint32_t ctrl_flags,
    uint32_t access_right,const void *params,size_t params_size,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rmapi_status_t s=nvx_gsp_rm_control_submit(manager,client,object,
        command,rpc_flags,ctrl_flags,access_right,params,params_size,scratch,
        scratch_size,response,response_capacity,out);
    return s==NVX_GSP_RMAPI_OK?finish_sync(manager,out,scratch,scratch_size,
        response,response_capacity,timeout_ms,poll_interval_ms,delay_ms,
        delay_context):s;
}

_Static_assert(sizeof(nvx_gsp_channel_alloc_params_t)==376U,
               "NV_CHANNEL_ALLOC_PARAMS R535 ABI size changed");
_Static_assert(offsetof(nvx_gsp_channel_alloc_params_t,gpfifo_offset)==8U,
               "NV_CHANNEL_ALLOC_PARAMS GPFIFO offset mismatch");
_Static_assert(offsetof(nvx_gsp_channel_alloc_params_t,userd_offset)==72U,
               "NV_CHANNEL_ALLOC_PARAMS USERD offsets mismatch");
_Static_assert(offsetof(nvx_gsp_channel_alloc_params_t,instance_mem)==152U,
               "NV_CHANNEL_ALLOC_PARAMS memory descriptors mismatch");

nvx_gsp_rmapi_status_t nvx_gsp_rmapi_alloc_ampere_channel_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t device,
    uint32_t channel_handle,const nvx_gsp_channel_alloc_params_t *params,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_channel_alloc_params_t wire={0};
    uint64_t ring_bytes;
    if(!params||!client||!device||!channel_handle||
       !params->h_object_error||!params->h_vaspace||
       params->gpfifo_entries<2U||
       (params->gpfifo_entries&(params->gpfifo_entries-1U))!=0U||
       (params->gpfifo_offset&7U)!=0U)
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    ring_bytes=(uint64_t)params->gpfifo_entries*8U;
    if(params->gpfifo_offset>UINT64_MAX-ring_bytes)
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;

    /*
     * Copy fields individually so C struct padding is zeroed before the
     * versioned wire payload crosses the host/GSP boundary.
     */
#define COPY_FIELD(field) wire.field=params->field
    COPY_FIELD(h_object_error);COPY_FIELD(h_object_buffer);
    COPY_FIELD(gpfifo_offset);COPY_FIELD(gpfifo_entries);COPY_FIELD(flags);
    COPY_FIELD(h_context_share);COPY_FIELD(h_vaspace);COPY_FIELD(h_handle_vaspace);
    COPY_FIELD(engine_type);COPY_FIELD(cid);COPY_FIELD(subdevice_id);
    COPY_FIELD(h_object_ecc_error);COPY_FIELD(h_phys_channel_group);
    COPY_FIELD(internal_flags);COPY_FIELD(process_id);COPY_FIELD(sub_process_id);
    COPY_FIELD(tpc_config_id);
    wire.instance_mem=params->instance_mem;
    wire.userd_mem=params->userd_mem;
    wire.ramfc_mem=params->ramfc_mem;
    wire.mthdbuf_mem=params->mthdbuf_mem;
    wire.error_notifier_mem=params->error_notifier_mem;
    wire.ecc_error_notifier_mem=params->ecc_error_notifier_mem;
    for(size_t i=0U;i<NVX_GSP_RM_MAX_SUBDEVICES;i++) {
        wire.h_userd_memory[i]=params->h_userd_memory[i];
        wire.userd_offset[i]=params->userd_offset[i];
    }
    for(size_t i=0U;i<NVX_GSP_RM_CHANNEL_IV_DWORDS;i++) {
        wire.encrypt_iv[i]=params->encrypt_iv[i];
        wire.decrypt_iv[i]=params->decrypt_iv[i];
    }
    for(size_t i=0U;i<NVX_GSP_RM_CHANNEL_NONCE_DWORDS;i++)
        wire.hmac_nonce[i]=params->hmac_nonce[i];
#undef COPY_FIELD
    return nvx_gsp_rm_alloc_sync(manager,client,device,channel_handle,
        NVX_GSP_RM_CLASS_AMPERE_CHANNEL_GPFIFO_A,0U,&wire,sizeof(wire),
        scratch,scratch_size,response,response_capacity,timeout_ms,
        poll_interval_ms,delay_ms,delay_context,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rmapi_bind_channel_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t channel,
    uint32_t engine_type,void *scratch,size_t scratch_size,void *response,
    size_t response_capacity,uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    uint8_t params[4];
    /* NVA06F_CTRL_BIND_PARAMS from NVIDIA's public SDK. */
    put32(params,engine_type);
    return nvx_gsp_rm_control_sync(manager,client,channel,
        NVX_GSP_RM_CTRL_BIND_CHANNEL,0U,0U,0U,params,sizeof(params),
        scratch,scratch_size,response,response_capacity,timeout_ms,
        poll_interval_ms,delay_ms,delay_context,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rmapi_schedule_channel_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t client,uint32_t channel,int enable,
    void *scratch,size_t scratch_size,void *response,size_t response_capacity,
    uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    uint8_t params[12]={0};
    if(enable!=0&&enable!=1)return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    /* NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS: bEnable, bSkipSubmit, bSkipEnable. */
    put32(params,enable?1U:0U);
    put32(params+4U,0U);
    put32(params+8U,0U);
    return nvx_gsp_rm_control_sync(manager,client,channel,
        NVX_GSP_RM_CTRL_GPFIFO_SCHEDULE,0U,0U,0U,params,sizeof(params),
        scratch,scratch_size,response,response_capacity,timeout_ms,
        poll_interval_ms,delay_ms,delay_context,out);
}

nvx_gsp_rmapi_status_t nvx_gsp_rm_free_sync(
    nvx_gsp_rpc_manager_t *manager,uint32_t root,uint32_t parent,
    uint32_t object,void *scratch,size_t scratch_size,void *response,
    size_t response_capacity,uint32_t timeout_ms,uint32_t poll_interval_ms,
    nvx_gsp_rmapi_delay_fn delay_ms,void *delay_context,
    nvx_gsp_rmapi_result_t *out)
{
    nvx_gsp_rmapi_status_t s=nvx_gsp_rm_free_submit(manager,root,parent,
        object,scratch,scratch_size,response,response_capacity,out);
    return s==NVX_GSP_RMAPI_OK?finish_sync(manager,out,scratch,scratch_size,
        response,response_capacity,timeout_ms,poll_interval_ms,delay_ms,
        delay_context):s;
}

nvx_gsp_rmapi_status_t nvx_gsp_rmapi_decode_status(
    const nvx_gsp_rmapi_result_t *op,const void *response,size_t response_size,
    uint32_t *out_status)
{
    const uint8_t *p=(const uint8_t *)response;
    size_t offset;
    if(!op||!response||!out_status||
       overlaps(op,sizeof(*op),response,response_size)||
       overlaps(out_status,sizeof(*out_status),op,sizeof(*op))||
       overlaps(out_status,sizeof(*out_status),response,response_size))
        return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    *out_status=UINT32_MAX;
    if(op->function==NVX_GSP_RPC_FN_RM_ALLOC) {
        if(response_size<ALLOC_HEADER_BYTES)return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
        offset=16U;
    } else if(op->function==NVX_GSP_RPC_FN_RM_CONTROL) {
        if(response_size<CONTROL_HEADER_BYTES)return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
        offset=12U;
    } else if(op->function==NVX_GSP_RPC_FN_FREE) {
        if(response_size<FREE_HEADER_BYTES)return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
        offset=12U;
    } else if(op->function==NVX_GSP_RPC_FN_MAP_MEMORY_DMA) {
        if(response_size<NVX_GSP_RM_MAP_MEMORY_DMA_RESPONSE_BYTES)
        return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
        offset=NVX_GSP_RM_MAP_MEMORY_DMA_STATUS_OFFSET;
    } else if(op->function==NVX_GSP_RPC_FN_UNMAP_MEMORY_DMA) {
        if(response_size<NVX_GSP_RM_UNMAP_MEMORY_DMA_RESPONSE_BYTES)
            return NVX_GSP_RMAPI_RESPONSE_TOO_SMALL;
        offset=NVX_GSP_RM_UNMAP_MEMORY_DMA_STATUS_OFFSET;
    } else return NVX_GSP_RMAPI_INVALID_ARGUMENT;
    *out_status=get32(p+offset);
    return *out_status==0U?NVX_GSP_RMAPI_OK:NVX_GSP_RMAPI_REMOTE_ERROR;
}
