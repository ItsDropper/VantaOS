/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvx_gsp_rmapi.h"
#include "nvx_gsp_dma_map.h"
#include "nvx_gsp_ring.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static uint32_t expected_function;
static uint8_t captured[4096];
static size_t captured_size;
static unsigned submissions;
static int auto_complete;
static nvx_gsp_rpc_status_t fake_state=NVX_GSP_RPC_PENDING;
static void *fake_response;
static size_t fake_response_capacity,fake_response_size;
static size_t history_size[64];
static unsigned fail_submission;
static unsigned fail_submission_2;
static unsigned pending_submission;
static uint32_t injected_remote_status;
static uint32_t injected_remote_status_2;
static uint8_t history[64][4096];

nvx_gsp_rpc_status_t nvx_gsp_rpc_pump(
    nvx_gsp_rpc_manager_t *manager,void *scratch,size_t scratch_size,
    nvx_gsp_rpc_view_t *unmatched)
{
    (void)manager;(void)scratch;(void)scratch_size;
    if(unmatched)memset(unmatched,0,sizeof(*unmatched));
    return auto_complete?NVX_GSP_RPC_COMPLETE:NVX_GSP_RPC_PENDING;
}

nvx_gsp_rpc_status_t nvx_gsp_rpc_query(
    nvx_gsp_rpc_manager_t *manager,const nvx_gsp_rpc_handle_t *handle,
    nvx_gsp_rpc_result_t *result)
{
    (void)manager;(void)handle;
    if(result){memset(result,0,sizeof(*result));result->status=fake_state;
        result->response_size=fake_response_size;}
    return fake_state;
}

nvx_gsp_rpc_status_t nvx_gsp_rpc_release(
    nvx_gsp_rpc_manager_t *manager,nvx_gsp_rpc_handle_t *handle)
{
    (void)manager;
    if(fake_state==NVX_GSP_RPC_PENDING)return NVX_GSP_RPC_BUSY;
    if(handle)*handle=(nvx_gsp_rpc_handle_t){0};
    return NVX_GSP_RPC_OK;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0]|((uint32_t)p[1]<<8U)|
           ((uint32_t)p[2]<<16U)|((uint32_t)p[3]<<24U);
}

nvx_gsp_rpc_status_t nvx_gsp_rpc_submit(
    nvx_gsp_rpc_manager_t *manager,uint32_t version,uint32_t signature,
    uint32_t request_function,uint32_t response_function,
    const void *payload,size_t payload_size,void *scratch,size_t scratch_size,
    void *response,size_t response_capacity,nvx_gsp_rpc_handle_t *out_handle)
{
    (void)manager;(void)scratch;(void)scratch_size;
    assert(version==NVX_GSP_RPC_HEADER_VERSION_R535);
    assert(signature==NVX_GSP_RPC_SIGNATURE_R535);
    assert(request_function==expected_function||
           (expected_function==NVX_GSP_RPC_FN_RM_ALLOC&&
            request_function==NVX_GSP_RPC_FN_FREE));
    assert(response_function==request_function);
    assert(payload_size<=sizeof(captured));
    memcpy(captured,payload,payload_size);captured_size=payload_size;
    if(submissions<64U){history_size[submissions]=payload_size;
        memcpy(history[submissions],payload,payload_size);}
    submissions++;
    fake_response=response;fake_response_capacity=response_capacity;
    fake_response_size=payload_size;
    if(auto_complete&&response&&response_capacity) {
        memset(response,0,response_capacity);
        uint32_t remote_status=0U;
        if(submissions==fail_submission)remote_status=injected_remote_status;
        if(submissions==fail_submission_2)remote_status=injected_remote_status_2;
        if(remote_status) {
            size_t status_offset=request_function==NVX_GSP_RPC_FN_RM_ALLOC?16U:12U;
            if(status_offset+4U<=response_capacity) {
                uint8_t *response_bytes=(uint8_t *)response;
                response_bytes[status_offset]=(uint8_t)remote_status;
                response_bytes[status_offset+1U]=(uint8_t)(remote_status>>8U);
                response_bytes[status_offset+2U]=(uint8_t)(remote_status>>16U);
                response_bytes[status_offset+3U]=(uint8_t)(remote_status>>24U);
            }
        }
    }
    fake_state=(submissions==pending_submission)?NVX_GSP_RPC_PENDING:
        (auto_complete?NVX_GSP_RPC_COMPLETE:NVX_GSP_RPC_PENDING);
    *out_handle=(nvx_gsp_rpc_handle_t){.generation=7U,.slot=2U,.valid=1U};
    return NVX_GSP_RPC_OK;
}

static void no_delay(uint32_t ms,void *context)
{
    (void)ms;(void)context;
}

int main(void)
{
    assert(sizeof(nvx_gsp_map_memory_dma_t) == 56U);
    assert(offsetof(nvx_gsp_map_memory_dma_t, offset) == 16U);
    assert(offsetof(nvx_gsp_map_memory_dma_t, length) == 24U);
    assert(offsetof(nvx_gsp_map_memory_dma_t, flags) == 32U);
    assert(offsetof(nvx_gsp_map_memory_dma_t, dma_offset) == 48U);
    assert(sizeof(nvx_gsp_unmap_memory_dma_t) == 40U);
    assert(offsetof(nvx_gsp_unmap_memory_dma_t, flags) == 16U);
    assert(offsetof(nvx_gsp_unmap_memory_dma_t, dma_offset) == 24U);
    assert(offsetof(nvx_gsp_unmap_memory_dma_t, size) == 32U);
    assert(NVX_GSP_DMA_MAP_FLAG_OFFSET_FIXED == UINT32_C(0x00008000));

    nvx_gsp_rpc_manager_t manager={0};
    nvx_gsp_rmapi_result_t op={0};
    uint8_t scratch[4096],response[4096];
    const uint8_t params[]={0x11U,0x22U,0x33U,0x44U};
    uint32_t status=UINT32_MAX;

    expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
    assert(nvx_gsp_rm_alloc_submit(&manager,1U,2U,3U,0x97U,0xA5U,
        params,sizeof(params),scratch,sizeof(scratch),response,sizeof(response),&op)==NVX_GSP_RMAPI_OK);
    assert(op.handle.valid && op.function==expected_function && captured_size==36U);
    assert(le32(captured+0U)==1U && le32(captured+4U)==2U);
    assert(le32(captured+8U)==3U && le32(captured+12U)==0x97U);
    assert(le32(captured+16U)==0U && le32(captured+20U)==4U);
    assert(le32(captured+24U)==0xA5U);
    assert(memcmp(captured+32U,params,sizeof(params))==0);
    memset(response,0,captured_size);response[16U]=0U;
    op.function=NVX_GSP_RPC_FN_RM_ALLOC;
    assert(nvx_gsp_rmapi_decode_status(&op,response,32U,&status)==NVX_GSP_RMAPI_OK);
    response[16U]=5U;
    assert(nvx_gsp_rmapi_decode_status(&op,response,32U,&status)==NVX_GSP_RMAPI_REMOTE_ERROR);
    assert(status==5U);

    expected_function=NVX_GSP_RPC_FN_RM_CONTROL;
    assert(nvx_gsp_rm_control_submit(&manager,0x10U,0x20U,0x30U,1U,2U,3U,
        params,sizeof(params),scratch,sizeof(scratch),response,sizeof(response),&op)==NVX_GSP_RMAPI_OK);
    assert(captured_size==44U && le32(captured+0U)==0x10U);
    assert(le32(captured+4U)==0x20U && le32(captured+8U)==0x30U);
    assert(le32(captured+12U)==0U && le32(captured+16U)==4U);
    assert(le32(captured+20U)==1U && le32(captured+24U)==2U);
    assert(le32(captured+28U)==3U && le32(captured+32U)==0U);
    assert(memcmp(captured+40U,params,sizeof(params))==0);
    op.function=NVX_GSP_RPC_FN_RM_CONTROL;
    memset(response,0,sizeof(response));
    assert(nvx_gsp_rmapi_decode_status(&op,response,40U,&status)==NVX_GSP_RMAPI_OK);

    expected_function=NVX_GSP_RPC_FN_FREE;
    assert(nvx_gsp_rm_free_submit(&manager,4U,5U,6U,scratch,sizeof(scratch),
        response,sizeof(response),&op)==NVX_GSP_RMAPI_OK);
    assert(captured_size==16U && le32(captured+0U)==4U);
    assert(le32(captured+4U)==5U && le32(captured+8U)==6U);
    assert(le32(captured+12U)==0U);
    op.function=NVX_GSP_RPC_FN_FREE;
    response[12U]=0U;
    assert(nvx_gsp_rmapi_decode_status(&op,response,16U,&status)==NVX_GSP_RMAPI_OK);

    assert(nvx_gsp_rm_alloc_submit(&manager,1U,2U,3U,4U,0U,params,
        NVX_GSP_RMAPI_MAX_PARAMS+1U,scratch,sizeof(scratch),response,
        sizeof(response),&op)==NVX_GSP_RMAPI_INVALID_ARGUMENT);
    {
        nvx_gsp_map_memory_dma_t map={0};
        nvx_gsp_unmap_memory_dma_t unmap={0};
        uint64_t mapped_offset=UINT64_MAX;
        map.client=1U;map.device=2U;map.dma=3U;map.memory=4U;
        map.offset=UINT64_C(0x1122334455667788);
        map.length=UINT64_C(0x10000);map.flags=5U;map.flags2=6U;
        map.kind_override=7U;map.dma_offset=UINT64_C(0xABCDEF00);
        expected_function=NVX_GSP_RPC_FN_MAP_MEMORY_DMA;
        assert(nvx_gsp_rm_map_memory_dma_submit(&manager,&map,scratch,sizeof(scratch),
            response,sizeof(response),&op)==NVX_GSP_RMAPI_OK);
        assert(captured_size==64U && le32(captured+0U)==1U && le32(captured+12U)==4U);
        assert(le32(captured+16U)==0x55667788U && le32(captured+20U)==0x11223344U);
        assert(le32(captured+24U)==0x10000U && le32(captured+32U)==5U);
        assert(le32(captured+36U)==6U && le32(captured+40U)==7U);
        assert(le32(captured+48U)==0xABCDEF00U);
        memset(response,0,sizeof(response));
        response[48U]=0x78U;response[49U]=0x56U;response[50U]=0x34U;response[51U]=0x12U;
        op.function=NVX_GSP_RPC_FN_MAP_MEMORY_DMA;
        assert(nvx_gsp_rmapi_decode_status(&op,response,
            NVX_GSP_RM_MAP_MEMORY_DMA_RESPONSE_BYTES,&status)==NVX_GSP_RMAPI_OK);
        response[NVX_GSP_RM_MAP_MEMORY_DMA_STATUS_OFFSET]=1U;
        assert(nvx_gsp_rmapi_decode_status(&op,response,
            NVX_GSP_RM_MAP_MEMORY_DMA_RESPONSE_BYTES,&status)==NVX_GSP_RMAPI_REMOTE_ERROR);
        response[NVX_GSP_RM_MAP_MEMORY_DMA_STATUS_OFFSET]=0U;
        assert(nvx_gsp_rm_map_memory_dma_result(&op,response,60U,&mapped_offset)==NVX_GSP_RMAPI_OK);
        assert(mapped_offset==UINT64_C(0x12345678));

        unmap.client=1U;unmap.device=2U;unmap.dma=3U;unmap.memory=4U;
        unmap.flags=8U;unmap.dma_offset=UINT64_C(0x1000);unmap.size=UINT64_C(0x2000);
        expected_function=NVX_GSP_RPC_FN_UNMAP_MEMORY_DMA;
        assert(nvx_gsp_rm_unmap_memory_dma_submit(&manager,&unmap,scratch,sizeof(scratch),
            response,sizeof(response),&op)==NVX_GSP_RMAPI_OK);
        assert(captured_size==48U && le32(captured+0U)==1U && le32(captured+16U)==8U);
        assert(le32(captured+24U)==0x1000U && le32(captured+32U)==0x2000U);
        op.function=NVX_GSP_RPC_FN_UNMAP_MEMORY_DMA;
        memset(response,0,sizeof(response));
        assert(nvx_gsp_rmapi_decode_status(&op,response,
            NVX_GSP_RM_UNMAP_MEMORY_DMA_RESPONSE_BYTES,&status)==NVX_GSP_RMAPI_OK);
        response[NVX_GSP_RM_UNMAP_MEMORY_DMA_STATUS_OFFSET]=1U;
        assert(nvx_gsp_rmapi_decode_status(&op,response,
            NVX_GSP_RM_UNMAP_MEMORY_DMA_RESPONSE_BYTES,&status)==NVX_GSP_RMAPI_REMOTE_ERROR);
    }
    assert(submissions==5U);

    /* Output objects must never alias the RPC scratch or response buffers. */
    {
        union {
            nvx_gsp_rmapi_result_t result;
            uint8_t bytes[4096];
        } scratch_alias;
        union {
            nvx_gsp_rmapi_result_t result;
            uint8_t bytes[4096];
        } response_alias;
        uint32_t decoded_status = 0U;
        uint64_t mapped_offset = 0U;
        memset(&scratch_alias, 0, sizeof(scratch_alias));
        memset(&response_alias, 0, sizeof(response_alias));
        expected_function = NVX_GSP_RPC_FN_RM_ALLOC;
        assert(nvx_gsp_rm_alloc_submit(&manager,1U,2U,3U,4U,0U,params,
            sizeof(params),scratch_alias.bytes,sizeof(scratch_alias.bytes),
            response,sizeof(response),&scratch_alias.result)==
            NVX_GSP_RMAPI_INVALID_ARGUMENT);
        assert(submissions==5U);

        op.function=NVX_GSP_RPC_FN_MAP_MEMORY_DMA;
        op.handle.valid=1U;
        assert(nvx_gsp_rmapi_wait(&manager,&op,scratch,sizeof(scratch),
            &op,sizeof(op),1U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_INVALID_ARGUMENT);
        assert(nvx_gsp_rmapi_decode_status(&op,&op,sizeof(op),
            &decoded_status)==NVX_GSP_RMAPI_INVALID_ARGUMENT);
        assert(nvx_gsp_rm_map_memory_dma_result(&op,response_alias.bytes,
            sizeof(response_alias.bytes),(uint64_t *)(void *)response_alias.bytes)==
            NVX_GSP_RMAPI_INVALID_ARGUMENT);
        assert(mapped_offset==0U);
    }

    /* Pending operations retain their handle on timeout and decode only
       complete, bounded responses. */
    {
        auto_complete=0;
        fake_state=NVX_GSP_RPC_PENDING;
        fake_response_size=32U;
        op.function=NVX_GSP_RPC_FN_RM_ALLOC;
        op.handle.valid=1U;
        op.response_size=0U;
        memset(response,0,sizeof(response));
        assert(nvx_gsp_rmapi_wait(&manager,&op,scratch,sizeof(scratch),
            response,sizeof(response),2U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_TIMEOUT);
        assert(op.handle.valid&&op.response_size==0U);

        auto_complete=1;
        fake_state=NVX_GSP_RPC_COMPLETE;
        response[16U]=0U;
        assert(nvx_gsp_rmapi_wait(&manager,&op,scratch,sizeof(scratch),
            response,sizeof(response),2U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_OK);
        assert(op.handle.valid&&op.response_size==32U);

        response[16U]=5U;
        assert(nvx_gsp_rmapi_wait(&manager,&op,scratch,sizeof(scratch),
            response,sizeof(response),2U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_REMOTE_ERROR);
        fake_state=NVX_GSP_RPC_DEVICE_LOST;
        assert(nvx_gsp_rmapi_wait(&manager,&op,scratch,sizeof(scratch),
            response,sizeof(response),2U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_RPC_ERROR);
    }

    {
        nvx_gsp_rm_core_objects_t objects={0};
        auto_complete=1;
        expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
        assert(nvx_gsp_rm_create_core_objects(&manager,0x10U,0x20U,0x30U,
            0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,sizeof(scratch),
            response,sizeof(response),20U,1U,no_delay,NULL,&objects)==NVX_GSP_RMAPI_OK);
        assert(objects.client_created&&objects.device_created&&objects.vaspace_created);
        assert(objects.in_flight_stage==0U);
        assert(history_size[5]==152U);
        assert(le32(history[5]+0U)==0U && le32(history[5]+8U)==0x10U);
        assert(le32(history[5]+12U)==NVX_GSP_RM_CLASS_ROOT);
        assert(le32(history[5]+20U)==120U);
        assert(le32(history[5]+32U)==0x10U);
        assert(memcmp(history[5]+40U,"VantaOS",7U)==0);
        assert(history_size[6]==88U);
        assert(le32(history[6]+8U)==0x20U);
        assert(le32(history[6]+12U)==NVX_GSP_RM_CLASS_DEVICE_0);
        assert(le32(history[6]+20U)==56U);
        assert(le32(history[6]+48U)==0U);
        assert(le32(history[6]+56U)==0U);
        assert(history_size[7]==56U);
        assert(le32(history[7]+8U)==0x30U);
        assert(le32(history[7]+12U)==NVX_GSP_RM_CLASS_MEMORY_VIRTUAL);
        assert(le32(history[7]+20U)==24U);
        assert(le32(history[7]+40U)==0xFFFFFFFFU);
        assert(fake_response==response&&fake_response_capacity==sizeof(response));
        expected_function=NVX_GSP_RPC_FN_RM_CONTROL;
        assert(nvx_gsp_rmapi_bind_channel_sync(&manager,0x10U,0x40U,0x17U,
            scratch,sizeof(scratch),response,sizeof(response),20U,1U,
            no_delay,NULL,&op)==NVX_GSP_RMAPI_OK);
        assert(history_size[8]==44U);
        assert(le32(history[8]+8U)==NVX_GSP_RM_CTRL_BIND_CHANNEL);
        assert(le32(history[8]+40U)==0x17U);
        assert(nvx_gsp_rmapi_schedule_channel_sync(&manager,0x10U,0x40U,1,
            scratch,sizeof(scratch),response,sizeof(response),20U,1U,
            no_delay,NULL,&op)==NVX_GSP_RMAPI_OK);
        assert(history_size[9]==52U);
        assert(le32(history[9]+8U)==NVX_GSP_RM_CTRL_GPFIFO_SCHEDULE);
        assert(le32(history[9]+40U)==1U);
        assert(le32(history[9]+44U)==0U&&le32(history[9]+48U)==0U);
        {
            nvx_gsp_channel_alloc_params_t channel_params={0};
            channel_params.h_object_error=0x11U;
            channel_params.gpfifo_offset=UINT64_C(0x100000);
            channel_params.gpfifo_entries=64U;
            channel_params.h_vaspace=0x30U;
            channel_params.engine_type=0x17U;
            expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
            assert(nvx_gsp_rmapi_alloc_ampere_channel_sync(&manager,0x10U,0x20U,
                0x41U,&channel_params,scratch,sizeof(scratch),response,
                sizeof(response),20U,1U,no_delay,NULL,&op)==NVX_GSP_RMAPI_OK);
            assert(history_size[10]==408U);
            assert(le32(history[10]+8U)==0x41U);
            assert(le32(history[10]+12U)==NVX_GSP_RM_CLASS_AMPERE_CHANNEL_GPFIFO_A);
            assert(le32(history[10]+20U)==376U);
            assert(le32(history[10]+32U)==0x11U);
            assert(le32(history[10]+40U)==0x100000U);
            assert(le32(history[10]+48U)==64U);
            assert(le32(history[10]+60U)==0x30U);
            assert(le32(history[10]+168U)==0x17U);
        }
        /* Successful teardown frees children before parents and is idempotent. */
        expected_function=NVX_GSP_RPC_FN_FREE;
        assert(nvx_gsp_rm_destroy_core_objects(&manager,&objects,scratch,
            sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_OK);
        assert(!objects.vaspace_created&&!objects.device_created&&
               !objects.client_created);
        assert(history_size[11]==16U&&le32(history[11]+4U)==0x20U&&
               le32(history[11]+8U)==0x30U);
        assert(history_size[12]==16U&&le32(history[12]+4U)==0x10U&&
               le32(history[12]+8U)==0x20U);
        assert(history_size[13]==16U&&le32(history[13]+4U)==0U&&
               le32(history[13]+8U)==0x10U);
        assert(nvx_gsp_rm_destroy_core_objects(&manager,&objects,scratch,
            sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_OK);

        /* If a child free fails, its parent must not be freed. */
        objects=(nvx_gsp_rm_core_objects_t){
            .client_handle=0x10U,.device_handle=0x20U,.vaspace_handle=0x30U,
            .client_created=1U,.device_created=1U,.vaspace_created=1U};
        fail_submission=submissions+1U;
        injected_remote_status=0x17U;
        assert(nvx_gsp_rm_destroy_core_objects(&manager,&objects,scratch,
            sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_REMOTE_ERROR);
        assert(objects.vaspace_created&&objects.device_created&&
               objects.client_created);
        assert(le32(captured+4U)==0x20U&&le32(captured+8U)==0x30U);
        fail_submission=0U;
        assert(nvx_gsp_rm_destroy_core_objects(&manager,&objects,scratch,
            sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
            NVX_GSP_RMAPI_OK);
        assert(!objects.vaspace_created&&!objects.device_created&&
               !objects.client_created);
        /* Allocation failure rolls back only objects that were created. */
        {
            unsigned before=submissions;
            nvx_gsp_rm_core_objects_t failed={0};
            expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
            fail_submission=before+2U; /* device allocation returns an RM error */
            injected_remote_status=0x17U;
            assert(nvx_gsp_rm_create_core_objects(&manager,0x51U,0x52U,0x53U,
                0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL,
                &failed)==NVX_GSP_RMAPI_REMOTE_ERROR);
            assert(!failed.client_created&&!failed.device_created&&
                   !failed.vaspace_created&&failed.in_flight_stage==0U);
            assert(submissions==before+3U); /* root alloc, failed device, free root */
            assert(le32(history[before+2U]+4U)==0U&&
                   le32(history[before+2U]+8U)==0x51U);
            fail_submission=0U;
        }
        /* If rollback cannot free a child, retain its parent and report it. */
        {
            unsigned before=submissions;
            nvx_gsp_rm_core_objects_t failed={0};
            expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
            fail_submission=before+3U; /* VA-space allocation fails */
            injected_remote_status=0x17U;
            fail_submission_2=before+4U; /* device rollback fails */
            injected_remote_status_2=0x18U;
            assert(nvx_gsp_rm_create_core_objects(&manager,0x61U,0x62U,0x63U,
                0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL,
                &failed)==NVX_GSP_RMAPI_CLEANUP_FAILED);
            assert(!failed.vaspace_created&&failed.device_created&&
                   failed.client_created&&failed.in_flight_stage==0U);
            assert(submissions==before+4U); /* no parent free after child failure */
            assert(le32(history[before+3U]+4U)==0x61U&&
                   le32(history[before+3U]+8U)==0x62U);
            fail_submission=0U;fail_submission_2=0U;
            expected_function=NVX_GSP_RPC_FN_FREE;
            assert(nvx_gsp_rm_destroy_core_objects(&manager,&failed,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_OK);
            assert(!failed.client_created&&!failed.device_created);
        }
        /* A timed-out root allocation retains its exact RPC handle and resumes. */
        {
            unsigned before=submissions;
            nvx_gsp_rm_core_objects_t pending={0};
            auto_complete=0;
            fake_state=NVX_GSP_RPC_PENDING;
            expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
            assert(nvx_gsp_rm_create_core_objects(&manager,0x71U,0x72U,0x73U,
                0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,
                sizeof(scratch),response,sizeof(response),2U,1U,no_delay,NULL,
                &pending)==NVX_GSP_RMAPI_TIMEOUT);
            assert(pending.in_flight_stage==NVX_GSP_RM_CORE_CREATE_CLIENT);
            assert(pending.in_flight_operation.handle.valid);
            assert(!pending.client_created&&!pending.device_created&&
                   !pending.vaspace_created);
            assert(pending.operation[0].status==NVX_GSP_RMAPI_TIMEOUT);
            assert(pending.operation[0].remote_status==UINT32_MAX);
            assert(nvx_gsp_rm_create_core_objects(&manager,0x71U,0x72U,0x73U,
                0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL,
                &pending)==NVX_GSP_RMAPI_BUSY);
            assert(nvx_gsp_rm_destroy_core_objects(&manager,&pending,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_BUSY);
            assert(pending.in_flight_stage==NVX_GSP_RM_CORE_CREATE_CLIENT&&
                   pending.in_flight_operation.handle.valid);
            auto_complete=1;
            fake_state=NVX_GSP_RPC_COMPLETE;
            memset(response,0,sizeof(response));
            assert(nvx_gsp_rm_resume_core_objects(&manager,&pending,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_OK);
            assert(pending.in_flight_stage==0U&&
                   !pending.in_flight_operation.handle.valid);
            assert(pending.client_created&&pending.device_created&&
                   pending.vaspace_created);
            assert(pending.operation[0].status==NVX_GSP_RMAPI_OK);
            assert(pending.operation[0].remote_status==0U);
            assert(pending.operation[0].response_size>=32U);
            assert(submissions==before+3U);
            expected_function=NVX_GSP_RPC_FN_FREE;

            /* A timed-out child free resumes the same operation before parents. */
            before=submissions;
            auto_complete=0;
            fake_state=NVX_GSP_RPC_PENDING;
            assert(nvx_gsp_rm_destroy_core_objects(&manager,&pending,scratch,
                sizeof(scratch),response,sizeof(response),2U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_TIMEOUT);
            assert(pending.in_flight_stage==NVX_GSP_RM_CORE_FREE_VASPACE);
            assert(pending.in_flight_operation.handle.valid);
            assert(pending.vaspace_created&&pending.device_created&&
                   pending.client_created);
            assert(pending.operation[3].status==NVX_GSP_RMAPI_TIMEOUT);
            auto_complete=1;
            fake_state=NVX_GSP_RPC_COMPLETE;
            memset(response,0,sizeof(response));
            assert(nvx_gsp_rm_destroy_core_objects(&manager,&pending,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_OK);
            assert(pending.in_flight_stage==0U&&
                   !pending.in_flight_operation.handle.valid);
            assert(!pending.vaspace_created&&!pending.device_created&&
                   !pending.client_created);
            assert(pending.operation[3].status==NVX_GSP_RMAPI_OK);
            assert(pending.operation[3].remote_status==0U);
            assert(pending.operation[3].response_size==16U);
            assert(submissions==before+3U);
            assert(le32(history[before]+4U)==0x72U&&
                   le32(history[before]+8U)==0x73U);
            assert(le32(history[before+1U]+4U)==0x71U&&
                   le32(history[before+1U]+8U)==0x72U);
            assert(le32(history[before+2U]+4U)==0U&&
                   le32(history[before+2U]+8U)==0x71U);
        }
        /* Rollback timeout keeps the root client and its free handle for resume. */
        {
            unsigned before=submissions;
            nvx_gsp_rm_core_objects_t failed={0};
            auto_complete=1;
            fake_state=NVX_GSP_RPC_COMPLETE;
            expected_function=NVX_GSP_RPC_FN_RM_ALLOC;
            fail_submission=before+2U; /* device allocation gets a definitive RM error */
            injected_remote_status=0x17U;
            pending_submission=before+3U; /* rollback root-client free times out */
            assert(nvx_gsp_rm_create_core_objects(&manager,0x81U,0x82U,0x83U,
                0U,UINT64_C(1)<<40U,(UINT64_C(1)<<48U)-1U,scratch,
                sizeof(scratch),response,sizeof(response),2U,1U,no_delay,NULL,
                &failed)==NVX_GSP_RMAPI_CLEANUP_FAILED);
            assert(failed.client_created&&!failed.device_created&&
                   !failed.vaspace_created);
            assert(failed.in_flight_stage==NVX_GSP_RM_CORE_FREE_CLIENT);
            assert(failed.in_flight_operation.handle.valid);
            assert(submissions==before+3U);
            fail_submission=0U;
            injected_remote_status=0U;
            pending_submission=0U;
            expected_function=NVX_GSP_RPC_FN_FREE;
            fake_state=NVX_GSP_RPC_COMPLETE;
            memset(response,0,sizeof(response));
            assert(nvx_gsp_rm_destroy_core_objects(&manager,&failed,scratch,
                sizeof(scratch),response,sizeof(response),20U,1U,no_delay,NULL)==
                NVX_GSP_RMAPI_OK);
            assert(!failed.client_created&&!failed.device_created&&
                   !failed.vaspace_created&&failed.in_flight_stage==0U);
        }
        auto_complete=0;
    }
    return 0;
}
