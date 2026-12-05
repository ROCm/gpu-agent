
/*
Copyright (c) Advanced Micro Devices, Inc. All rights reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

     http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/
//----------------------------------------------------------------------------
///
/// \file
/// rdc watch thread header
///
//----------------------------------------------------------------------------

#ifndef __AGA_SMI_WATCH_HPP__
#define __AGA_SMI_WATCH_HPP__

#include <set>
#include <mutex>
#include <atomic>
#include <bitset>
#include <memory>
#include <unordered_map>
#include <semaphore.h>
#include "nic/sdk/include/sdk/base.hpp"
#include "nic/sdk/lib/thread/thread.hpp"
#include "nic/sdk/lib/event_thread/event_thread.hpp"
#include "nic/gpuagent/api/internal/aga_gpu_watch.hpp"
#include "nic/gpuagent/api/include/aga_init.hpp"
#include "nic/gpuagent/api/smi/smi.hpp"

using std::set;
using std::unordered_map;

/// \brief    bounded per subscriber frame queue
/// NOTE:
/// single producer / single consumer ring of power frames (producer: smi-power,
/// consumer: the subscriber's gRPC thread) plus a full frame mailbox holding
/// the latest unsent full frame of each subscribed watch (producer:
/// smi-watcher). producers never wait: a full ring drops the new frame and a
/// replaced unsent full frame counts as dropped
struct gpu_watch_sub_queue_s {
    /// GPUs one power pass can publish, the backend's GPU count at subscribe
    uint32_t max_gpu;
    /// preallocated slots, AGA_GPU_WATCH_SUB_QUEUE_DEPTH passes of max_gpu
    /// one-GPU frames (rounded up to a power of two)
    uint32_t depth;
    /// bytes per slot, one GPU per frame
    uint32_t slot_size;
    /// depth preallocated slots
    uint8_t *slots;
    /// next slot to fill, written by smi-power only
    std::atomic<uint32_t> head;
    /// next slot to drain, written by the gRPC thread only
    std::atomic<uint32_t> tail;
    /// power ticks with a dropped frame (once per tick) plus replaced full
    /// frames, for this subscriber so far
    std::atomic<uint64_t> dropped;
    /// seq of the last power tick counted in dropped, smi-power only
    uint64_t drop_seq;
    /// protects full; smi-watcher and the gRPC thread only
    std::mutex full_mu;
    /// latest unsent full frame of each subscribed watch
    vector<std::shared_ptr<const aga_gpu_watch_info_t>> full;
    /// posted on every enqueue and on release
    sem_t wake;
    /// dropped count last logged, smi-watcher only
    uint64_t dropped_logged;
    /// time of the last drop warning in ns, smi-watcher only
    uint64_t drop_warn_ns;

    gpu_watch_sub_queue_s();
    ~gpu_watch_sub_queue_s();
};

/// \defgroup AGA_SMI_WATCH global state for rdc interactions
/// \ingroup AGA
/// @{

namespace aga {

/// \brief per clients interested in each gpu watch
typedef struct gpu_watch_client_info_s {
    /// set of client contexts
    set<aga_gpu_watch_client_ctxt_t *> client_set;
} gpu_watch_client_info_t;

/// \brief gpu watch and client context map with gpu watch id as the key
typedef unordered_map<aga_obj_key_t, gpu_watch_client_info_t,
                      aga_obj_key_hash> gpu_watch_map_t;

/// \brief    per gpu watch subscriber information
typedef struct gpu_watch_subscriber_db_s {
    /// gpu watch map indexed/keyed by gpu watch key
    gpu_watch_map_t gpu_watch_map;
} gpu_watch_subscriber_db_t;

/// \brief    internal structure to hold gpu watch subscriber information
typedef struct gpu_watch_subscriber_info_s {
    /// gpu watch id
    aga_obj_key_t gpu_watch_id;
    /// client context representing the subscriber
    aga_gpu_watch_client_ctxt_t *client_ctxt;
} gpu_watch_subscriber_info_t;

/// \brief    sampling tier of a watch attribute
typedef enum gpu_watch_tier_e {
    /// operator facing signals, sampled every max(fast period, 1 s)
    GPU_WATCH_TIER_FAST  = 0,
    /// counters, sampled every slow period
    GPU_WATCH_TIER_SLOW  = 1,
    /// gpu metrics power family, 1 ms floor; sampled with the FAST tier
    /// (every max(fast period, 1 s)) while the smi-watcher owns it, else
    /// every fast period by the smi-power thread
    GPU_WATCH_TIER_POWER = 2,
} gpu_watch_tier_t;

/// \brief    what the 1 s smi-watcher tick has to sample
typedef struct gpu_watch_tick_plan_s {
    /// FAST tier (and POWER, when watcher owned) is due this tick
    bool fast_due;
    /// SLOW tier is due this tick, only ever set together with fast_due
    bool slow_due;
    /// true while the smi-watcher sweep owns the POWER tier fields, false
    /// while the smi-power thread owns them (see smi_watch_power_active())
    bool power_by_watcher;
} gpu_watch_tick_plan_t;

/// \brief    subscribed watches the smi-power thread samples for
/// NOTE:
/// immutable once published; rebuilt by the smi-watcher on subscribe,
/// unsubscribe and inactive subscriber cleanup, and handed over with
/// smi_watch_power_view_set()
typedef struct gpu_watch_power_view_s {
    /// a subscribed watch that requests at least one POWER tier attr
    typedef struct watch_s {
        /// gpu watch id
        aga_obj_key_t key;
        /// number of GPUs of the watch
        uint32_t num_gpu;
        /// index of each GPU in the backend's GPU handle list
        uint32_t gpu_idx[AGA_MAX_GPU];
        /// uuid of each GPU, in gpu_idx[] order
        aga_obj_key_t gpu_key[AGA_MAX_GPU];
        /// number of requested POWER tier attrs
        uint32_t num_attrs;
        /// requested POWER tier attrs, in spec order
        aga_gpu_watch_attr_id_t attr_id[AGA_GPU_WATCH_POWER_ATTRS_MAX];
        /// queues of the watch's subscribers, each gets a power frame per GPU
        /// read; the view keeps them alive until it is replaced
        vector<std::shared_ptr<gpu_watch_sub_queue_t>> queues;
    } watch_t;
    /// watches with at least one POWER tier attr and one subscriber
    vector<watch_t> watches;
    /// union of the watches' GPU indices: the GPUs read every power tick
    std::bitset<AGA_MAX_GPU> gpus;
} gpu_watch_power_view_t;

/// \brief    a watchable GPU attr and the tier it is sampled at
/// NOTE:
/// the tier is carried per entry because it does not follow attr id order,
/// e.g. GPU_MEMORY_USAGE sits among the fast ids but needs its own smi call
typedef struct gpu_watch_field_s {
    /// watch attribute id
    aga_gpu_watch_attr_id_t id;
    /// sampling tier the attribute belongs to
    gpu_watch_tier_t tier;
} gpu_watch_field_t;

/// \brief    list of all watchable GPU attrs, shared by all SMI backends
extern vector<gpu_watch_field_t> g_watch_field_list;

/// \brief    populate the watchable GPU attr list, called once at watcher init
void smi_watch_field_list_init(void);

/// \brief    set the watcher fast and the slow tier sampling periods
/// \param[in] fast_ms      watcher fast period in ms, 0 selects the default
/// \param[in] slow_secs    slow tier period in seconds, 0 selects the default
void smi_watch_set_periods(uint32_t fast_ms, uint32_t slow_secs);

/// \brief    current watcher fast period, in ms
uint32_t smi_watch_fast_period_ms(void);

/// \brief    current slow tier sampling period, in seconds
uint32_t smi_watch_slow_period(void);

/// \brief    sampling tier of a watch attribute
/// \param[in] id    watch attribute id
/// \return   GPU_WATCH_TIER_POWER or GPU_WATCH_TIER_SLOW for the attrs in
///           those tiers, GPU_WATCH_TIER_FAST otherwise
gpu_watch_tier_t smi_watch_attr_tier(aga_gpu_watch_attr_id_t id);

/// \brief    plan one smi-watcher timer tick (smi-watcher thread only)
/// NOTE:
/// FAST is due once every max(fast period, AGA_GPU_WATCH_FAST_TIER_MIN_MS)
/// ms, SLOW on the first fast due tick and then once every slow period
/// \param[out] plan    tiers due this tick
void smi_watch_tick_plan(gpu_watch_tick_plan_t *plan);

/// \brief    backend check of a watcher fast period at GPU watch create,
///           before any state is changed
/// \param[in] fast_ms    requested fast period in ms, 0 selects the default
/// \return   SDK_RET_OK if the backend can serve the period,
///           SDK_RET_OP_NOT_SUPPORTED or SDK_RET_INVALID_ARG otherwise
sdk_ret_t smi_watch_period_check(uint32_t fast_ms);

/// \brief    backend hook: one gpu metrics read for one GPU, filling only the
///           power tier fields
/// \param[in]  gpu_idx    index of the GPU in the backend's GPU handle list
/// \param[out] fields     watch record whose power tier fields are filled
/// \return    SDK_RET_OK on success, error code otherwise
sdk_ret_t smi_watch_power_read(uint32_t gpu_idx,
                               aga_gpu_watch_fields_t *fields);

/// \brief    start the smi-power thread, parked until a sub-second fast period
///           and a subscribed watch with a POWER tier attr exist
/// NOTE:
/// a start failure is logged and remembered; the smi-watcher keeps the POWER
/// tier and smi_watch_power_thread_failed() returns true
/// \param[in] num_gpu    number of GPUs in the backend's GPU handle list
/// \return   SDK_RET_OK on success, error code otherwise
sdk_ret_t smi_watch_power_thread_start(uint32_t num_gpu);

/// \brief    backend hook: start the power tier sampler once the GPUs exist
/// \return   SDK_RET_OK on success or when the backend has no power tier,
///           error code otherwise
sdk_ret_t smi_watch_power_start(void);

/// \brief    stop and join the smi-power thread; no-op if it is not running
/// NOTE:
/// called before the smi-watcher is stopped and before the SMI library is
/// shut down; returns within one power tick plus one sleep (100 ms parked).
/// the thread cannot be started again afterwards
void smi_watch_power_thread_stop(void);

/// \brief    true if starting the smi-power thread was attempted and failed
bool smi_watch_power_thread_failed(void);

/// \brief    true while the smi-power thread owns the POWER tier fields
bool smi_watch_power_active(void);

/// \brief    seqlock read of one GPU's POWER tier record; never blocks the
///           smi-power thread
/// \param[in]  gpu_idx    index of the GPU in the backend's GPU handle list
/// \param[out] out        watch record whose POWER tier fields are filled
/// \return   true if the smi-power thread samples this GPU and out was
///           filled, false (out untouched) if the caller must read the POWER
///           tier itself
bool smi_watch_power_snapshot(uint32_t gpu_idx, aga_gpu_watch_fields_t *out);

/// \brief    publish the subscribed watches to the smi-power thread
/// \param[in] view    new immutable power view, nullptr for none
void smi_watch_power_view_set(
         std::shared_ptr<const gpu_watch_power_view_t> view);

/// \brief    power ticks overrun by the smi-power thread since start, counted
///           only while it is active
uint64_t smi_watch_missed_ticks(void);

/// \brief    allocate a subscriber frame queue with all its slots
/// \param[in] max_gpu    GPUs one power pass can publish (the backend's GPU
///                       count), sizes the ring
/// \return   the queue, nullptr on allocation failure
std::shared_ptr<gpu_watch_sub_queue_t> smi_watch_sub_queue_alloc(
                                           uint32_t max_gpu);

/// \brief    attach a frame queue to a new subscriber (smi-watcher, at
///           subscribe, before the subscriber is added to the map)
/// \param[in] ctxt       subscriber client context
/// \param[in] max_gpu    GPUs one power pass can publish (the backend's GPU
///                       count), sizes the ring
/// \return   SDK_RET_OK on success, SDK_RET_OOM if the queue can't be allocated
sdk_ret_t smi_watch_sub_attach(aga_gpu_watch_client_ctxt_t *ctxt,
                               uint32_t max_gpu);

/// \brief    enqueue one GPU's power frame for one subscriber (smi-power
///           only), right after that GPU's read
/// NOTE:
/// never waits and never allocates: a full ring drops the frame and counts
/// its tick once; a ring that fills mid-pass delivers only some GPUs of that
/// tick, the others keep their previous value at the receiver
/// \param[in] q               subscriber frame queue
/// \param[in] watch           power view watch the frame is for
/// \param[in] pos             position of the GPU in watch->gpu_idx[]
/// \param[in] seq             power tick sequence number, shared by the
///                            frames of one pass
/// \param[in] missed_ticks    power ticks overrun so far
/// \return   true if enqueued, false if dropped
bool smi_watch_sub_queue_push_power(
         gpu_watch_sub_queue_t *q,
         const gpu_watch_power_view_t::watch_t *watch,
         uint32_t pos, uint64_t seq, uint64_t missed_ticks);

/// \brief    enqueue one full frame for one subscriber (smi-watcher only);
///           replaces, and counts as dropped, the watch's unsent full frame
/// \param[in] q       subscriber frame queue
/// \param[in] info    full frame, shared by the watch's subscribers
void smi_watch_sub_queue_push_full(gpu_watch_sub_queue_t *q,
         std::shared_ptr<const aga_gpu_watch_info_t> info);

/// \brief    enqueue one full frame per subscribed watch to each of its live
///           subscribers (smi-watcher, every fast period)
/// \param[in] db            subscriber db
/// \param[in] skip_power    leave the POWER tier attrs out of the frames,
///                          true while the smi-power thread publishes them
void smi_watch_notify_full(gpu_watch_subscriber_db_t *db, bool skip_power);

/// \brief    collect subscribers whose write failed and log grown drop
///           counts, rate limited per subscriber (smi-watcher, every tick)
/// NOTE:
/// write_failed is read once per subscriber, so a failed subscriber is listed
/// with every watch it is on; the caller must erase all the listed pairs
/// before it releases any of their contexts
/// \param[in]  db        subscriber db
/// \param[out] failed    subscribers to clean up, one entry per (watch,
///                       subscriber) pair
void smi_watch_sub_reap(gpu_watch_subscriber_db_t *db,
                        vector<gpu_watch_subscriber_info_t> *failed);

/// \brief    let a removed subscriber's gRPC thread exit (smi-watcher, after
///           the subscriber was erased from the map and the power view)
/// NOTE:
/// the gRPC thread frees ctxt as soon as it sees client_inactive, so ctxt must
/// not be touched after this call
/// \param[in] ctxt    subscriber client context
void smi_watch_sub_client_release(aga_gpu_watch_client_ctxt_t *ctxt);

/// \brief    subscriber writer loop, run on the subscriber's gRPC thread until
///           the subscriber is released: writes the pending full frames, then
///           drains the power frames in order
/// \param[in] ctxt    subscriber client context with its queue attached
void smi_watch_sub_writer_loop(aga_gpu_watch_client_ctxt_t *ctxt);

#ifdef AMD_SMI
/// energy counter resolution (uJ/count), defined in the backend smi_api.cc
extern float g_energy_counter_resolution;

/// \brief    fill the power tier fields of a watch record from one gpu metrics
///           read; the single conversion shared by every power tier reader
/// NOTE:
/// NA values stay UINT64_MAX, never 0
/// \param[in]  metrics    gpu metrics read for the GPU
/// \param[out] fields     watch record whose power tier fields are filled
static inline void
smi_watch_fill_power_fields (const amdsmi_gpu_metrics_t *metrics,
                             aga_gpu_watch_fields_t *fields)
{
    double energy_res;

    // power and voltages, widening the uint16 NA sentinel
    fields->gpu_power_usage =
        AGA_WIDEN_UINT16_NA(metrics->current_socket_power, UINT64_MAX);
    fields->gfx_voltage = AGA_WIDEN_UINT16_NA(metrics->voltage_gfx, UINT64_MAX);
    fields->soc_voltage = AGA_WIDEN_UINT16_NA(metrics->voltage_soc, UINT64_MAX);
    fields->mem_voltage = AGA_WIDEN_UINT16_NA(metrics->voltage_mem, UINT64_MAX);
    // scale the raw accumulator to uJ like GPUGet; fall back to the default
    // resolution if the GPUGet status path has not initialized the global yet
    if (metrics->energy_accumulator == UINT64_MAX) {
        fields->energy_consumed = UINT64_MAX;
    } else {
        energy_res = (g_energy_counter_resolution != 0.0) ?
                         g_energy_counter_resolution : 15.3;
        fields->energy_consumed =
            (uint64_t)((double)metrics->energy_accumulator * energy_res);
    }
    // violation accumulators, as is (amdsmi_get_violation_status copies the
    // same gpu metrics fields unchanged)
    fields->viol_current_acc_counter = metrics->accumulation_counter;
    fields->viol_proc_hot_residency_acc = metrics->prochot_residency_acc;
    fields->viol_ppt_residency_acc = metrics->ppt_residency_acc;
    fields->viol_socket_thermal_residency_acc =
        metrics->socket_thm_residency_acc;
    fields->viol_vr_thermal_residency_acc = metrics->vr_thm_residency_acc;
    fields->viol_hbm_thermal_residency_acc = metrics->hbm_thm_residency_acc;
    // gpu metrics timestamps, as is
    fields->firmware_timestamp = metrics->firmware_timestamp;
    fields->system_clock_counter = metrics->system_clock_counter;
}
#endif    // AMD_SMI

/// \@}

}    // namespace aga

#endif    // __AGA_SMI_WATCH_HPP__
