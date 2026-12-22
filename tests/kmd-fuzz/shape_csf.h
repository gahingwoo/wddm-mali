/* SPDX-License-Identifier: GPL-2.0 */
/* The Panthor requests (csf.h's structs), for shape.h. */
#pragma once
#include "shape.h"
#include "../../drivers/malicsf/csf.h"

static const struct shape sh_sync_op = { 0, sizeof(struct csf_sync_op), {
    SF(struct csf_sync_op, flags, SF_FLAGS), SF(struct csf_sync_op, handle, SF_HANDLE),
    SF(struct csf_sync_op, timeline_value, SF_SMALL) } };
static const struct shape sh_bind_op = { 0, sizeof(struct csf_vm_bind_op), {
    SF(struct csf_vm_bind_op, flags, SF_FLAGS), SF(struct csf_vm_bind_op, bo_handle, SF_HANDLE),
    SF(struct csf_vm_bind_op, bo_offset, SF_SIZE), SF(struct csf_vm_bind_op, va, SF_VA),
    SF(struct csf_vm_bind_op, size, SF_SIZE),
    SAS(struct csf_vm_bind_op, syncs.array, syncs.count, syncs.stride, &sh_sync_op) } };
static const struct shape sh_queue_create = { 0, sizeof(struct csf_queue_create), {
    SF(struct csf_queue_create, priority, SF_SMALL), SF(struct csf_queue_create, ringbuf_size, SF_SIZE) } };
static const struct shape sh_queue_submit = { 0, sizeof(struct csf_queue_submit), {
    SF(struct csf_queue_submit, queue_index, SF_COUNT), SF(struct csf_queue_submit, stream_size, SF_STRIDE),
    SF(struct csf_queue_submit, stream_addr, SF_VA),
    SAS(struct csf_queue_submit, syncs.array, syncs.count, syncs.stride, &sh_sync_op) } };
static const struct shape sh_bo_sync_op = { 0, sizeof(struct csf_bo_sync_op), {
    SF(struct csf_bo_sync_op, handle, SF_HANDLE), SF(struct csf_bo_sync_op, type, SF_COUNT),
    SF(struct csf_bo_sync_op, offset, SF_SIZE), SF(struct csf_bo_sync_op, size, SF_SIZE) } };

static const struct shape csf_shapes[] = {
    { MALIKM_NR_GET_CAP, sizeof(struct csf_get_cap_args), { SF(struct csf_get_cap_args, capability, SF_ANY) } },
    { MALIKM_NR_PANTHOR_DEV_QUERY, sizeof(struct csf_dev_query), {
        SF(struct csf_dev_query, type, SF_COUNT), SF(struct csf_dev_query, size, SF_ARRAY),
        SF(struct csf_dev_query, pointer, SF_ARRAY) } },
    { MALIKM_NR_PANTHOR_VM_CREATE, sizeof(struct csf_vm_create_args), {
        SF(struct csf_vm_create_args, user_va_range, SF_VA) } },
    { MALIKM_NR_PANTHOR_VM_DESTROY, sizeof(struct csf_vm_destroy_args), {
        SF(struct csf_vm_destroy_args, id, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_VM_BIND, sizeof(struct csf_vm_bind_args), {
        SF(struct csf_vm_bind_args, vm_id, SF_HANDLE), SF(struct csf_vm_bind_args, flags, SF_COUNT),
        SAS(struct csf_vm_bind_args, ops.array, ops.count, ops.stride, &sh_bind_op) } },
    { MALIKM_NR_PANTHOR_VM_GET_STATE, sizeof(struct csf_vm_get_state_args), {
        SF(struct csf_vm_get_state_args, vm_id, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_BO_CREATE, sizeof(struct csf_bo_create_args), {
        SF(struct csf_bo_create_args, size, SF_SIZE), SF(struct csf_bo_create_args, flags, SF_COUNT),
        SF(struct csf_bo_create_args, exclusive_vm_id, SF_COUNT) } },
    { MALIKM_NR_PANTHOR_BO_MMAP_OFFSET, sizeof(struct csf_bo_mmap_offset_args), {
        SF(struct csf_bo_mmap_offset_args, handle, SF_HANDLE) } },
    { MALIKM_NR_GEM_CLOSE, sizeof(struct csf_gem_close_args), { SF(struct csf_gem_close_args, handle, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_BO_SET_LABEL, sizeof(struct csf_bo_set_label_args), {
        SF(struct csf_bo_set_label_args, handle, SF_HANDLE), SF(struct csf_bo_set_label_args, label, SF_ARRAY) } },
    { MALIKM_NR_PANTHOR_BO_SYNC, sizeof(struct csf_bo_sync_args), {
        SAS(struct csf_bo_sync_args, ops.array, ops.count, ops.stride, &sh_bo_sync_op) } },
    { MALIKM_NR_PANTHOR_BO_QUERY_INFO, sizeof(struct csf_bo_query_info_args), {
        SF(struct csf_bo_query_info_args, handle, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_GROUP_CREATE, sizeof(struct csf_group_create_args), {
        SAS(struct csf_group_create_args, queues.array, queues.count, queues.stride, &sh_queue_create),
        SF(struct csf_group_create_args, max_compute_cores, SF_COUNT),
        SF(struct csf_group_create_args, max_fragment_cores, SF_COUNT),
        SF(struct csf_group_create_args, max_tiler_cores, SF_COUNT),
        SF(struct csf_group_create_args, priority, SF_COUNT),
        SF(struct csf_group_create_args, compute_core_mask, SF_COUNT),
        SF(struct csf_group_create_args, fragment_core_mask, SF_COUNT),
        SF(struct csf_group_create_args, tiler_core_mask, SF_COUNT),
        SF(struct csf_group_create_args, vm_id, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_GROUP_DESTROY, sizeof(struct csf_group_destroy_args), {
        SF(struct csf_group_destroy_args, group_handle, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_GROUP_SUBMIT, sizeof(struct csf_group_submit_args), {
        SF(struct csf_group_submit_args, group_handle, SF_HANDLE),
        SAS(struct csf_group_submit_args, queue_submits.array, queue_submits.count, queue_submits.stride,
            &sh_queue_submit) } },
    { MALIKM_NR_PANTHOR_GROUP_GET_STATE, sizeof(struct csf_group_get_state_args), {
        SF(struct csf_group_get_state_args, group_handle, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_TILER_HEAP_CREATE, sizeof(struct csf_heap_create_args), {
        SF(struct csf_heap_create_args, vm_id, SF_HANDLE), SF(struct csf_heap_create_args, initial_chunk_count, SF_COUNT),
        SF(struct csf_heap_create_args, chunk_size, SF_FLAGS), SF(struct csf_heap_create_args, max_chunks, SF_SMALL),
        SF(struct csf_heap_create_args, target_in_flight, SF_ANY) } },
    { MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY, sizeof(struct csf_heap_destroy_args), {
        SF(struct csf_heap_destroy_args, handle, SF_HANDLE) } },
    { MALIKM_NR_PANTHOR_SET_USER_MMIO_OFFSET, sizeof(struct csf_set_user_mmio_offset_args), {
        SF(struct csf_set_user_mmio_offset_args, offset, SF_ANY) } },
    { MALIKM_NR_SYNCOBJ_CREATE, sizeof(struct csf_syncobj_create), { SF(struct csf_syncobj_create, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_DESTROY, sizeof(struct csf_syncobj_destroy), {
        SF(struct csf_syncobj_destroy, handle, SF_HANDLE) } },
    { MALIKM_NR_SYNCOBJ_WAIT, sizeof(struct csf_syncobj_wait), {
        SA(struct csf_syncobj_wait, handles, count_handles, &sh_handle),
        SF(struct csf_syncobj_wait, timeout_nsec, SF_TIME), SF(struct csf_syncobj_wait, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_TIMELINE_WAIT, sizeof(struct csf_syncobj_timeline_wait), {
        SA(struct csf_syncobj_timeline_wait, handles, count_handles, &sh_handle),
        SA(struct csf_syncobj_timeline_wait, points, count_handles, &sh_point),
        SF(struct csf_syncobj_timeline_wait, timeout_nsec, SF_TIME),
        SF(struct csf_syncobj_timeline_wait, flags, SF_SMALL) } },
    { MALIKM_NR_SYNCOBJ_RESET, sizeof(struct csf_syncobj_array), {
        SA(struct csf_syncobj_array, handles, count_handles, &sh_handle) } },
    { MALIKM_NR_SYNCOBJ_SIGNAL, sizeof(struct csf_syncobj_array), {
        SA(struct csf_syncobj_array, handles, count_handles, &sh_handle) } },
    { MALIKM_NR_SYNCOBJ_TIMELINE_SIGNAL, sizeof(struct csf_syncobj_timeline_array), {
        SA(struct csf_syncobj_timeline_array, handles, count_handles, &sh_handle),
        SA(struct csf_syncobj_timeline_array, points, count_handles, &sh_point) } },
    { MALIKM_NR_SYNCOBJ_QUERY, sizeof(struct csf_syncobj_timeline_array), {
        SA(struct csf_syncobj_timeline_array, handles, count_handles, &sh_handle),
        SA(struct csf_syncobj_timeline_array, points, count_handles, &sh_point),
        SF(struct csf_syncobj_timeline_array, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_TRANSFER, sizeof(struct csf_syncobj_transfer), {
        SF(struct csf_syncobj_transfer, src_handle, SF_HANDLE), SF(struct csf_syncobj_transfer, dst_handle, SF_HANDLE),
        SF(struct csf_syncobj_transfer, src_point, SF_SMALL), SF(struct csf_syncobj_transfer, dst_point, SF_SMALL),
        SF(struct csf_syncobj_transfer, flags, SF_COUNT) } },
    { MALIKM_NR_SYNCOBJ_EXPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ), {
        SF(MALIKM_SYNCOBJ_SEQ, Handle, SF_HANDLE), SF(MALIKM_SYNCOBJ_SEQ, Seq, SF_SMALL) } },
    { MALIKM_NR_SYNCOBJ_IMPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ), {
        SF(MALIKM_SYNCOBJ_SEQ, Handle, SF_HANDLE), SF(MALIKM_SYNCOBJ_SEQ, Seq, SF_SMALL) } },
};
#define NSHAPES (sizeof(csf_shapes) / sizeof(csf_shapes[0]))
