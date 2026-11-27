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
/// smi layer mock API definitions
///
//----------------------------------------------------------------------------

#include <ctime>
#include <atomic>
#include <random>
#include <cstdlib>
#include <sstream>
#include <unistd.h>
#include <iomanip>
#include <iostream>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>
#include "nic/sdk/include/sdk/base.hpp"
#include "nic/sdk/lib/event_thread/event_thread.hpp"
#include "nic/gpuagent/core/aga_core.hpp"
#include "nic/gpuagent/core/ipc_msg.hpp"
#include "nic/gpuagent/core/trace.hpp"
#include "nic/gpuagent/api/aga_state.hpp"
#include "nic/gpuagent/api/include/aga_gpu.hpp"
#include "nic/gpuagent/api/include/aga_init.hpp"
#include "nic/gpuagent/api/include/aga_task.hpp"
#include "nic/gpuagent/api/smi/smi_api.hpp"
#include "nic/gpuagent/api/smi/smi_watch.hpp"
#include "nic/gpuagent/api/smi/smi_events.hpp"
#include "nic/gpuagent/api/smi/smi_api_mock_impl.hpp"

/// initial delay (in seconds) after which event monitoring starts
#define AGA_SMI_EVENT_MONITOR_START_DELAY    10.0
/// event monitoring frequency (in seconds)
#define AGA_SMI_EVENT_MONITOR_INTERVAL       3.0
/// initial delay after which watch field update starts (in seconds)
#define AGA_MOCK_WATCHER_START_DELAY         10.0
/// watch timer interval (in seconds), the smi-watcher tick
#define AGA_MOCK_WATCHER_INTERVAL            1.0
/// emulated violation status read per GPU on slow due ticks (in ms)
#define AGA_MOCK_WATCH_SLOW_DELAY_MS         100
/// interval of the AGA_MOCK_WATCH_TRACE_READS line (in ns)
#define AGA_MOCK_WATCH_TRACE_NS              (10ull * 1000000000ull)
/// largest AGA_MOCK_WATCH_READ_DELAY_US (1 s), keeps teardown bounded
#define AGA_MOCK_WATCH_READ_DELAY_US_MAX     1000000
/// largest AGA_MOCK_WATCH_SWEEP_DELAY_MS (10 s)
#define AGA_MOCK_WATCH_SWEEP_DELAY_MS_MAX    10000

/// number of GPUs mocked; by default 16, when PLATFORM is set to be helios the
/// number of GPUs is 4
uint16_t g_num_gpu_mock = 16;
/// global array of GPU handles
aga_gpu_handle_t g_gpu_handles[AGA_MAX_GPU];

/// struct to hold GPU information
typedef struct gpu_cfg_s {
    /// GPU id
    uint32_t gpu_id;
    /// GPU uuid
    aga_obj_key_t key;
    /// bdf
    std::string bdf;
    /// GPU handle
    aga_gpu_handle_t handle;
} gpu_cfg_t;

/// unordered map to store GPU config info
std::unordered_map<aga_gpu_handle_t, gpu_cfg_t> g_gpu_map;

namespace aga {

/// event database indexed by processor handle
unordered_map<aga_gpu_handle_t, gpu_event_db_entry_t> g_gpu_event_db;
/// event monitor thread instance
sdk::event_thread::event_thread *g_event_monitor_thread;

/// \brief    fill clock frequency ranges of the given GPU
/// \param[in] gpu_handle   GPU handle
/// \param[out] spec        spec to be filled
/// \return SDK_RET_OK or error code in case of failure
static sdk_ret_t
smi_fill_gpu_clock_frequency_spec_ (aga_gpu_handle_t gpu_handle,
                                    aga_gpu_spec_t *spec)
{
    // fill sClock spec
    spec->clock_freq[0].clock_type = AGA_GPU_CLOCK_TYPE_SYSTEM;
    spec->clock_freq[0].lo = 500;
    spec->clock_freq[0].hi = 1700;
    // fill mClock spec
    spec->clock_freq[1].clock_type = AGA_GPU_CLOCK_TYPE_MEMORY;
    spec->clock_freq[1].lo = 400;
    spec->clock_freq[1].hi = 1600;
    // fill video clock spec
    spec->clock_freq[2].clock_type = AGA_GPU_CLOCK_TYPE_VIDEO;
    spec->clock_freq[2].lo = 914;
    spec->clock_freq[2].hi = 1333;
    // fill data clock spec
    spec->clock_freq[3].clock_type = AGA_GPU_CLOCK_TYPE_DATA;
    spec->clock_freq[3].lo = 711;
    spec->clock_freq[3].hi = 1143;
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_init_immutable_attrs (aga_gpu_handle_t gpu_handle,
                              const aga_obj_key_t *gpu_key,
                              aga_gpu_spec_t *spec,
                              aga_gpu_status_t *status)
{
    // no need to do anything for mock
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_init_attrs (aga_gpu_handle_t gpu_handle, const aga_obj_key_t *gpu_key,
                    aga_gpu_spec_t *spec, aga_gpu_status_t *status)
{
    smi_gpu_init_immutable_attrs(gpu_handle, gpu_key, spec, status);
    smi_gpu_fill_spec(gpu_handle, gpu_key, spec);
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_fill_spec (aga_gpu_handle_t gpu_handle,
                   const aga_obj_key_t *gpu_key,
                   aga_gpu_spec_t *spec)
{
    spec->overdrive_level = 0;
    spec->perf_level = AGA_GPU_PERF_LEVEL_AUTO;

    // fill gpu and memory clock frequencies
    smi_fill_gpu_clock_frequency_spec_(gpu_handle, spec);
    spec->compute_partition_type = AGA_GPU_COMPUTE_PARTITION_TYPE_SPX;
    return SDK_RET_OK;
}

/// \brief    fill GPU enumeration ids info using the given GPU
/// \param[in] gpu_handle    GPU handle
/// \param[out] status    operational status to be filled
/// \return SDK_RET_OK or error code in case of failure
static sdk_ret_t
smi_fill_gpu_enumeration_id_status_ (aga_gpu_handle_t gpu_handle,
                                     aga_gpu_status_t *status)
{
    status->kfd_id = 58934;
    status->node_id = 3;
    status->drm_render_id = 128;
    status->drm_card_id = 3;
    return SDK_RET_OK;
}

/// \brief    fill list of pids using the given GPU
/// \param[in] gpu_handle GPU handle
/// \param[out] status    operational status to be filled
/// \return SDK_RET_OK or error code in case of failure
static sdk_ret_t
smi_fill_gpu_kfd_pid_status_ (aga_gpu_handle_t gpu_handle,
                              aga_gpu_status_t *status)
{
    // TODO: fill kfd pids when this data is available
    return SDK_RET_OK;
}

/// \brief      function to format firmware version
/// \param[out] fw_version    firmware component/version after formatting
/// \param[in]  block         firmware component name
/// \param[in]  version       firmware version
/// \return     none
static void
fill_gpu_fw_version_ (aga_gpu_fw_version_t *fw_version, const char *block,
                      const char *version)
{
    strncpy(fw_version->firmware, block, AGA_MAX_STR_LEN);
    strncpy(fw_version->version, version, AGA_MAX_STR_LEN);
}

/// \brief    fill supported and current frequencies of system clocks
/// \param[in] gpu_handle GPU handle
/// \param[out] status    operational status to be filled
/// \return SDK_RET_OK or error code in case of failure
static sdk_ret_t
smi_fill_clock_status_ (aga_gpu_handle_t gpu_handle, aga_gpu_status_t *status)
{
    for (uint32_t i = 0; i < AGA_GPU_MAX_CLOCK; i++) {
        auto clock_status = &status->clock_status[i];
        if (i < AGA_GPU_GFX_MAX_CLOCK) {
            // gfx clock
            clock_status->clock_type = AGA_GPU_CLOCK_TYPE_SYSTEM;
            clock_status->frequency = 138 + i;
            clock_status->locked = (i % 2);
            clock_status->deep_sleep =
                (clock_status->frequency <= 140) ? true : false;
        } else if (i < (AGA_GPU_GFX_MAX_CLOCK + AGA_GPU_MEM_MAX_CLOCK)) {
            // memory clock
            clock_status->clock_type = AGA_GPU_CLOCK_TYPE_MEMORY;
            clock_status->frequency = 900;
            clock_status->locked = false;
            clock_status->deep_sleep = false;
        } else if (i < (AGA_GPU_GFX_MAX_CLOCK + AGA_GPU_MEM_MAX_CLOCK +
                            AGA_GPU_VIDEO_MAX_CLOCK)) {
            // video clock
            clock_status->clock_type = AGA_GPU_CLOCK_TYPE_VIDEO;
            clock_status->frequency = 29;
            clock_status->locked = false;
            clock_status->deep_sleep = true;
        } else {
            // data clock
            clock_status->clock_type = AGA_GPU_CLOCK_TYPE_DATA;
            clock_status->frequency = 22;
            clock_status->locked = false;
            clock_status->deep_sleep = true;
        }
    }
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_fill_status (aga_gpu_handle_t gpu_handle,
                     const aga_obj_key_t *gpu_key,
                     uint32_t gpu_id,
                     aga_gpu_spec_t *spec, aga_gpu_status_t *status,
                     const aga_gpu_get_filter_t *filter)
{
    status->index = gpu_id;
    status->handle = gpu_handle;
    // fill the GPU serial number
    strncpy(status->serial_num, "PCB046982-0071", AGA_MAX_STR_LEN);
    // fill the GPU card series
    strncpy(status->card_series, "AMD INSTINCT MI300 (MCM) OAM AC MBA MSFT",
            AGA_MAX_STR_LEN);
    // fill the GPU card model
    strncpy(status->card_model, "102-G30211-00", AGA_MAX_STR_LEN);
    strncpy(status->market_name, "AMD Instinct MI300X", AGA_MAX_STR_LEN);
    // fill the GPU vendor information
    strncpy(status->card_vendor, "Advanced Micro Devices, Inc. [AMD/ATI]",
            AGA_MAX_STR_LEN);
    // fill the driver version
    strncpy(status->driver_version, "7.0.0", AGA_MAX_STR_LEN);
    // fill the vbios part number
    strncpy(status->vbios_part_number, "113-D65205-107", AGA_MAX_STR_LEN);
    // fill the vbios version
    strncpy(status->vbios_version, "022.040.003.041.000001", AGA_MAX_STR_LEN);
    // fill sku
    strncpy(status->card_sku, "D65205", AGA_MAX_STR_LEN);
    // fill the firmware version
    fill_gpu_fw_version_(&status->fw_version[1], "MEC2", "78");
    fill_gpu_fw_version_(&status->fw_version[2], "RLC", "17");
    fill_gpu_fw_version_(&status->fw_version[4], "SDMA2", "8");
    fill_gpu_fw_version_(&status->fw_version[7], "TA_RAS", "27.00.01.60");
    fill_gpu_fw_version_(&status->fw_version[8], "TA_XGMI", "32.00.00.19");
    fill_gpu_fw_version_(&status->fw_version[9], "VCN", "0x0110101b");
    // fill the memory vendor
    strncpy(status->memory_vendor, "hynix", AGA_MAX_STR_LEN);
    if (!AGA_GPU_SKIP(filter, skip_clock_status)) {
        smi_fill_clock_status_(gpu_handle, status);
    }
    // fill the PCIe bus id
    strncpy(status->pcie_status.pcie_bus_id, g_gpu_map[gpu_handle].bdf.c_str(),
            AGA_MAX_STR_LEN);
    if (!AGA_GPU_SKIP(filter, skip_pcie_status)) {
        status->pcie_status.slot_type = AGA_PCIE_SLOT_TYPE_OAM;
        status->pcie_status.width = 16;
        status->pcie_status.max_width = 16;
        status->pcie_status.speed = 16;
        status->pcie_status.max_speed = 32;
        status->pcie_status.bandwidth = 315;
    }
    // fill VRAM status
    status->vram_status.type = AGA_VRAM_TYPE_HBM;
    strcpy(status->vram_status.vendor, "hynix");
    status->vram_status.size = 196592;
    // fill VRAM max bandwidth mock value
    status->vram_status.max_bandwidth = 3276800;
    // fill the xgmi error count
    if (!AGA_GPU_SKIP(filter, skip_xgmi_status)) {
        status->xgmi_status.error_status = AGA_GPU_XGMI_STATUS_NO_ERROR;
    }
    // fill kfd pid info
    if (!AGA_GPU_SKIP(filter, skip_process_status)) {
        smi_fill_gpu_kfd_pid_status_(gpu_handle, status);
    }
    status->partition_id = 0;
    smi_fill_gpu_enumeration_id_status_(gpu_handle, status);
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_fill_stats (aga_gpu_handle_t gpu_handle,
                    const aga_obj_key_t *gpu_key,
                    bool is_partitioned,
                    uint32_t partition_id,
                    aga_gpu_handle_t first_partition_handle,
                    aga_gpu_stats_t *stats,
                    const aga_gpu_get_filter_t *filter)
{
    std::uniform_int_distribution<> distr(0, 90);
    std::random_device rd; // obtain a random number from hardware
    std::mt19937 gen(rd()); // seed the generator

    // fill the avg package power
    stats->avg_package_power = 90 + distr(gen) - distr(gen);
    // fill the current package power
    stats->package_power = 90 + distr(gen) - distr(gen);
    // synthetic UBB node power, partition 0 only
    stats->ubb_power =
        partition_id ? UINT64_MAX : (2100 + distr(gen) - distr(gen));
    // fill the GPU usage
    if (!AGA_GPU_SKIP(filter, skip_activity_stats)) {
        stats->usage.gfx_activity = distr(gen) % 100;
    }
    // fill VRAM usage
    if (!AGA_GPU_SKIP(filter, skip_vram_usage_stats)) {
        stats->vram_usage.total_vram = 196592;
        stats->vram_usage.used_vram = 1273;
        stats->vram_usage.free_vram =
            stats->vram_usage.total_vram - stats->vram_usage.used_vram;
        stats->vram_usage.total_visible_vram = 196592;
        stats->vram_usage.used_visible_vram = 1273;
        stats->vram_usage.free_visible_vram =
            stats->vram_usage.total_visible_vram -
                stats->vram_usage.used_visible_vram;
        stats->vram_usage.total_gtt = 128716;
        stats->vram_usage.used_gtt = 20;
        stats->vram_usage.free_gtt =
            stats->vram_usage.total_gtt - stats->vram_usage.used_gtt;
    }
    // fill the PCIe stats
    if (!AGA_GPU_SKIP(filter, skip_pcie_stats)) {
        ++stats->pcie_stats.replay_count;
        ++stats->pcie_stats.tx_bytes;
        ++stats->pcie_stats.recovery_count;
        ++stats->pcie_stats.replay_rollover_count;
        ++stats->pcie_stats.nack_sent_count;
        ++stats->pcie_stats.nack_received_count;
        ++stats->pcie_stats.rx_bytes;
        ++stats->pcie_stats.tx_bytes;
        ++stats->pcie_stats.bidir_bandwidth;
    }
    // fill the energy consumed
    stats->energy_consumed = 25293978861568 + distr(gen) - distr(gen);
    if (!AGA_GPU_SKIP(filter, skip_activity_stats)) {
        for (uint16_t i = 0; i < AMDSMI_MAX_NUM_XCC; i++) {
            stats->usage.gfx_busy_inst[i] = distr(gen) % 100 ;
        }
    }
    // fill violation stats
    if (!AGA_GPU_SKIP(filter, skip_violation_stats)) {
        stats->violation_stats.current_accumulated_counter = 123456 + distr(gen) - distr(gen);
        stats->violation_stats.processor_hot_residency_accumulated = 23456 + distr(gen) - distr(gen);
        stats->violation_stats.ppt_residency_accumulated = 34567 + distr(gen) - distr(gen);
        stats->violation_stats.socket_thermal_residency_accumulated = 45678 + distr(gen) - distr(gen);
        stats->violation_stats.vr_thermal_residency_accumulated = 56789 + distr(gen) - distr(gen);
        stats->violation_stats.hbm_thermal_residency_accumulated = 67890 + distr(gen) - distr(gen);
        stats->violation_stats.processor_hot_residency_percentage = distr(gen) % 100;
        stats->violation_stats.ppt_residency_percentage = distr(gen) % 100;
        stats->violation_stats.socket_thermal_residency_percentage = distr(gen) % 100;
        stats->violation_stats.vr_thermal_residency_percentage = distr(gen) % 100;
        stats->violation_stats.hbm_thermal_residency_percentage = distr(gen) % 100;

        for (uint16_t i = 0; i < AMDSMI_MAX_NUM_XCC; i++) {
            stats->violation_stats.gfx_clk_below_host_limit_power_accumulated[i] =
                1234 + distr(gen) - distr(gen);
            stats->violation_stats.gfx_clk_below_host_limit_thermal_accumulated[i] =
                2345 + distr(gen) - distr(gen);
            stats->violation_stats.gfx_low_utilization_accumulated[i] =
                3456 + distr(gen) - distr(gen);
            stats->violation_stats.gfx_clk_below_host_limit_total_accumulated[i] =
                4567 + distr(gen) - distr(gen);
            stats->violation_stats.gfx_clk_below_host_limit_power_percentage[i] =
                distr(gen) % 100;
            stats->violation_stats.gfx_clk_below_host_limit_thermal_percentage[i] =
                distr(gen) % 100;
            stats->violation_stats.gfx_low_utilization_percentage[i] =
                distr(gen) % 100;
            stats->violation_stats.gfx_clk_below_host_limit_total_percentage[i] =
                distr(gen) % 100;
        }
    }
    return SDK_RET_OK;
}

typedef struct gpu_event_cb_ctxt_s {
    aga_event_read_cb_t cb;
    void *ctxt;
} gpu_event_cb_ctxt_t;

// generate one event for each GPU
static inline bool
gpu_event_read_cb (void *obj, void *ctxt)
{
    timespec_t ts;
    aga_event_t event = {};
    aga_event_id_t event_id;
    void *event_buffer = event_get();
    gpu_entry *gpu = (gpu_entry *)obj;
    gpu_event_cb_ctxt_t *walk_ctxt = (gpu_event_cb_ctxt_t *)ctxt;

    event_id = event_buffer_get_event_id(event_buffer, 0);

    // get current time
    clock_gettime(CLOCK_REALTIME, &ts);
    // fill the event information
    event.id = event_id;
    event.timestamp = ts;
    event.gpu = gpu->key();
    strncpy(event.message, event_buffer_get_message(event_buffer, 0),
            AGA_MAX_EVENT_STR);
    event.message[AGA_MAX_EVENT_STR] = '\0';
    // call the callback now
    walk_ctxt->cb(&event, walk_ctxt->ctxt);
    return false;
}

sdk_ret_t
event_read (aga_event_read_cb_t cb, void *ctxt)
{
    gpu_event_cb_ctxt_t event_ctxt;

    event_ctxt.cb = cb;
    event_ctxt.ctxt = ctxt;
    gpu_db()->walk(gpu_event_read_cb, &event_ctxt);
    return SDK_RET_OK;
}

sdk_ret_t
smi_event_read_all (aga_event_read_cb_t cb, void *ctxt)
{
    return event_read(cb, ctxt);
}

sdk_ret_t
event_monitor_init (void)
{
    gpu_event_record_t null_event_record = {};

    // initialize the s/w state
    for (uint32_t d = 0; d < AGA_MOCK_NUM_GPU; d++) {
        SDK_SPINLOCK_INIT(&g_gpu_event_db[gpu_get_handle(d)].slock,
                          PTHREAD_PROCESS_SHARED);
    }
    return SDK_RET_OK;
}

sdk_ret_t
cleanup_event_listeners (vector<aga_event_listener_info_t>& listeners)
{
    aga_event_listener_info_t listener;

    for (auto it = listeners.begin(); it != listeners.end(); it++) {
        listener = *it;

        // if client context of one gpu is inactive,
        // we should erase the client context from all gpus
        // and all events related to this gRPC stream before
        // waking up the front end, otherwise the client contexts
        // stored for other gpus for the same subscribe request
        // will eventually lead to agent crash

        for (uint32_t d = 0; d < AGA_MOCK_NUM_GPU; d++) {
            // lock the event state for this device
            SDK_SPINLOCK_LOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
            for (uint32_t e = (AGA_EVENT_ID_NONE + 1); e <= AGA_EVENT_ID_MAX;
                 e++) {
                auto& event_record =
                    g_gpu_event_db[gpu_get_handle(d)].event_map[(aga_event_id_t)e];
                // erase the client
                event_record.client_info.client_set.erase(listener.client_ctxt);
            }
            // unlock the event state for this device
            SDK_SPINLOCK_UNLOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
        }
        // wakeup the front end thread so it can exit
        listener.client_ctxt->client_inactive = true;
        AGA_TRACE_INFO("Signaling frontend gRPC thread to quit, client {}, "
                       "client ctxt {}, stream {}",
                       listener.client_ctxt->client.c_str(),
                       (void *)listener.client_ctxt,
                       listener.client_ctxt->stream);
        pthread_cond_signal(&listener.client_ctxt->cond);
    }
    return SDK_RET_OK;
}

static sdk_ret_t
handle_events (uint32_t num_events, void *event_buffer)
{
    sdk_ret_t ret;
    timespec_t ts;
    gpu_entry *gpu;
    aga_gpu_handle_t gpu_handle;
    aga_event_t event = {};
    aga_event_id_t event_id;
    aga_event_client_ctxt_t *client_ctxt;
    aga_event_listener_info_t inactive_listener;
    vector<aga_event_listener_info_t> inactive_listeners;

    // get current time
    clock_gettime(CLOCK_REALTIME, &ts);
    // start processing all the events
    for (uint32_t i = 0; i < num_events; i++) {
        gpu_handle = event_buffer_get_gpu_handle(event_buffer, i);
        gpu = gpu_db()->find(gpu_handle);
        if (gpu == NULL) {
            continue;
        }
        event_id = event_buffer_get_event_id(event_buffer, i);
        auto& event_map = g_gpu_event_db[gpu_handle].event_map;

        // lock the event state for this device
        SDK_SPINLOCK_LOCK(&g_gpu_event_db[gpu_handle].slock);
        // update our event state
        auto& event_record = event_map[event_id];
        event_record.timestamp = ts;
        strncpy(event_record.message, event_buffer_get_message(event_buffer, i),
                AGA_MAX_EVENT_STR);
        event_record.message[AGA_MAX_EVENT_STR] = '\0';
        // fill the event record
        event.id = event_id;
        event.timestamp = ts;
        event.gpu = gpu->key();
        strncpy(event.message, event_buffer_get_message(event_buffer, i),
                AGA_MAX_EVENT_STR);
        event.message[AGA_MAX_EVENT_STR] = '\0';
        // walk thru all the clients that are interested in this event and
        // notify them
        for (auto client_set_it = event_record.client_info.client_set.begin();
             client_set_it != event_record.client_info.client_set.end();
             client_set_it++) {
             client_ctxt = *client_set_it;
            // invoke the event notification callback
            ret = client_ctxt->notify_cb(&event, *client_set_it);
            if (unlikely(ret != SDK_RET_OK)) {
                // add to list of clients not reachable
                inactive_listener.gpu_id = gpu->id();
                inactive_listener.event = event_id;
                inactive_listener.client_ctxt = *client_set_it;
                inactive_listeners.push_back(inactive_listener);
            }
        }
        // unlock the event state maintained for this device
        SDK_SPINLOCK_UNLOCK(&g_gpu_event_db[gpu_handle].slock);
    }
    // handle all the dead clients now
    cleanup_event_listeners(inactive_listeners);
    return SDK_RET_OK;
}

static void
event_monitor_timer_cb (sdk::event_thread::timer_t *timer)
{
    // handle all the events
    handle_events(1, event_get());
}

/// \brief process an event subscribe request from client
/// \param[in] req    pointer to incoming request
/// \return SDK_RET_OK if success or error code in case of failure
sdk_ret_t
process_event_subscribe_req (aga_event_subscribe_args_t *req)
{
    gpu_event_record_t event_record = {};

    for (size_t i = 0; i < req->events.size(); i++) {
        AGA_TRACE_DEBUG("Rcvd event {} subscribe request, client {}, "
                        "client ctxt {}, stream {}",  req->events[i],
                        req->client_ctxt->client.c_str(),
                        (void *)req->client_ctxt,
                        (void *)req->client_ctxt->stream);
        for (size_t g = 0; g < req->gpu_ids.size(); g++) {
            uint32_t d = req->gpu_ids[g];
            auto& event_map = g_gpu_event_db[gpu_get_handle(d)].event_map;

            // lock the event map for this device
            SDK_SPINLOCK_LOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
            // check if this event was of interest to any client or happened
            // already
            auto event_map_it = event_map.find(req->events[i]);
            if (event_map_it == event_map.end()) {
                // 1st time anyone is subscribing to this event
                event_record.client_info.client_set.insert(req->client_ctxt);
                event_map[req->events[i]] = event_record;
            } else {
                // atleast one client is already interested in this event, check
                // if this particular client already subscribed to this event
                auto set_it = event_map_it->second.client_info.client_set.find(
                                                       req->client_ctxt);
                if (set_it ==
                        event_map_it->second.client_info.client_set.end()) {
                    // this client is a new listener for this event
                    event_map_it->second.client_info.client_set.insert(
                                                         req->client_ctxt);
                } else {
                    // this client is already subscribed to this event
                }
            }
            // unlock the event map for this device
            SDK_SPINLOCK_UNLOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
        }
    }
    return SDK_RET_OK;
}

/// \brief callback function to process IPC msg from gRPC thread
///        to handle event subscription requests
/// \param[in] msg    received IPC message
/// \param[in] ctxt   opaque context (used when callback was registered)
static void
event_subscribe_ipc_cb (sdk::ipc::ipc_msg_ptr msg, const void *ctxt)
{
    sdk_ret_t ret;
    aga_event_subscribe_args_t *req;

    req = *(aga_event_subscribe_args_t **)msg->data();
    if (req == NULL) {
        AGA_TRACE_ERR("Ignoring NULL event subscribe request received");
        return;
    }
    ret = process_event_subscribe_req(req);
    sdk::ipc::respond(msg, &ret, sizeof(ret));
}

static void
event_monitor_thread_init (void *ctxt)
{
    static sdk::event_thread::timer_t event_monitor_timer;

    // initialize event monitoring state
    event_monitor_init();
    // subscribe to all IPC msgs of interest
    sdk::ipc::reg_request_handler(AGA_IPC_MSG_ID_EVENT_SUBSCRIBE,
                                  event_subscribe_ipc_cb, NULL);
    // start event monitoring timer
    sdk::event_thread::timer_init(&event_monitor_timer, event_monitor_timer_cb,
                                  AGA_SMI_EVENT_MONITOR_START_DELAY,
                                  AGA_SMI_EVENT_MONITOR_INTERVAL);
    sdk::event_thread::timer_start(&event_monitor_timer);
}

static void
event_monitor_thread_exit (void *ctxt)
{
    // cleanup the event state
    for (uint32_t d = 0; d < AGA_MOCK_NUM_GPU; d++) {
        SDK_SPINLOCK_LOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
        g_gpu_event_db[gpu_get_handle(d)].event_map.clear();
        SDK_SPINLOCK_UNLOCK(&g_gpu_event_db[gpu_get_handle(d)].slock);
    }
}

sdk_ret_t
spawn_event_monitor_thread (void)
{
    g_event_monitor_thread =
        sdk::event_thread::event_thread::factory(
            "event-monitor", AGA_THREAD_ID_EVENT_MONITOR,
            sdk::lib::THREAD_ROLE_CONTROL, 0x0, event_monitor_thread_init,
            event_monitor_thread_exit, NULL, // message
            sdk::lib::thread::priority_by_role(sdk::lib::THREAD_ROLE_CONTROL),
            sdk::lib::thread::sched_policy_by_role(sdk::lib::THREAD_ROLE_CONTROL),
            (THREAD_YIELD_ENABLE | THREAD_SYNC_IPC_ENABLE));
    SDK_ASSERT_TRACE_RETURN((g_event_monitor_thread != NULL), SDK_RET_ERR,
                            "GPU event monitor thread create failure");
    g_event_monitor_thread->start(NULL);
    return SDK_RET_OK;
}

//----------------------------------------------------------------------------
// mock watcher: smi-watcher thread (FAST/SLOW sweep, full frames, subscriber
// map) and the shared smi-power thread, fed with deterministic, monotonic
// synthetic values so cadence and freshness can be checked end to end
//----------------------------------------------------------------------------

/// \brief    mock watcher test knobs, read once from the environment
typedef struct mock_watch_knobs_s {
    /// AGA_MOCK_POWER_NA_FIELDS: bit i reads k_mock_power_fields[i] as NA
    uint32_t na_mask;
    /// AGA_MOCK_WATCH_READ_DELAY_US: busy wait per POWER read (smi-power)
    uint32_t read_delay_us;
    /// AGA_MOCK_WATCH_SWEEP_DELAY_MS: sleep per GPU per smi-watcher sweep
    uint32_t sweep_delay_ms;
    /// AGA_MOCK_WATCH_TRACE_READS=1: one read count INFO line every 10 s
    bool trace_reads;
} mock_watch_knobs_t;

/// \brief    a POWER tier field and its gpu_metrics field name
typedef struct mock_power_field_s {
    /// gpu_metrics field name, as accepted by AGA_MOCK_POWER_NA_FIELDS
    const char *name;
    /// watch record field
    uint64_t aga_gpu_watch_fields_t::*field;
} mock_power_field_t;

/// \brief    queue counters of a subscriber at the last trace line
typedef struct mock_watch_sub_mark_s {
    /// queue head (power frames enqueued so far)
    uint32_t head;
    /// queue dropped count
    uint64_t dropped;
} mock_watch_sub_mark_t;

/// POWER tier fields, named after the gpu_metrics fields they come from
static const mock_power_field_t k_mock_power_fields[] = {
    { "current_socket_power",     &aga_gpu_watch_fields_t::gpu_power_usage },
    { "voltage_gfx",              &aga_gpu_watch_fields_t::gfx_voltage },
    { "voltage_soc",              &aga_gpu_watch_fields_t::soc_voltage },
    { "voltage_mem",              &aga_gpu_watch_fields_t::mem_voltage },
    { "energy_accumulator",       &aga_gpu_watch_fields_t::energy_consumed },
    { "accumulation_counter",
      &aga_gpu_watch_fields_t::viol_current_acc_counter },
    { "prochot_residency_acc",
      &aga_gpu_watch_fields_t::viol_proc_hot_residency_acc },
    { "ppt_residency_acc",
      &aga_gpu_watch_fields_t::viol_ppt_residency_acc },
    { "socket_thm_residency_acc",
      &aga_gpu_watch_fields_t::viol_socket_thermal_residency_acc },
    { "vr_thm_residency_acc",
      &aga_gpu_watch_fields_t::viol_vr_thermal_residency_acc },
    { "hbm_thm_residency_acc",
      &aga_gpu_watch_fields_t::viol_hbm_thermal_residency_acc },
    { "firmware_timestamp",       &aga_gpu_watch_fields_t::firmware_timestamp },
    { "system_clock_counter",
      &aga_gpu_watch_fields_t::system_clock_counter },
};

/// smi-watcher thread instance
static sdk::event_thread::event_thread *g_watcher_thread;
/// gpu watch subscribers, smi-watcher thread only
static gpu_watch_subscriber_db_t g_gpu_watch_subscriber_db;
/// per GPU watch record, smi-watcher thread only; tiers not due on a tick
/// carry forward their last value
static aga_gpu_watch_fields_t g_watch_rec[AGA_MAX_GPU];
/// FAST and SLOW sweep sequence numbers, smi-watcher thread only
static uint64_t g_mock_fast_seq;
static uint64_t g_mock_slow_seq;
/// per GPU POWER read sequence and accumulated energy (in uJ); read by the
/// smi-power thread or, while it does not sample the GPU, by the smi-watcher
static std::atomic<uint64_t> g_mock_power_reads[AGA_MAX_GPU];
static std::atomic<uint64_t> g_mock_power_energy[AGA_MAX_GPU];
/// power ticks seen by the power read hook, for AGA_MOCK_WATCH_TRACE_READS
static std::atomic<uint64_t> g_mock_power_ticks{0};
/// read counts of the current trace window, smi-watcher thread only
static uint64_t g_mock_trace_fast;
static uint64_t g_mock_trace_slow;
static uint64_t g_mock_trace_full;
static uint64_t g_mock_trace_frames;
static uint64_t g_mock_trace_drops;
/// per subscriber queue counters at the last trace line, smi-watcher only
static unordered_map<aga_gpu_watch_client_ctxt_t *,
                     mock_watch_sub_mark_t> g_mock_sub_mark;

/// \brief    CLOCK_MONOTONIC now, in ns
static inline uint64_t
mock_mono_ns_ (void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ull) + (uint64_t)ts.tv_nsec;
}

/// \brief    parse a non-negative integer knob
/// \param[in] name    environment variable name
/// \param[in] max     largest accepted value; larger values are clamped
/// \return   the value, 0 if unset or invalid
static uint32_t
mock_watch_knob_uint_ (const char *name, uint32_t max)
{
    char *end;
    unsigned long val;
    const char *env = std::getenv(name);

    if ((env == NULL) || (*env == '\0')) {
        return 0;
    }
    val = strtoul(env, &end, 10);
    if ((*end != '\0') || (val > UINT32_MAX)) {
        AGA_TRACE_WARN("Ignoring invalid {}={}", name, env);
        return 0;
    }
    if (val > max) {
        AGA_TRACE_WARN("Clamping {}={} to {}", name, env, max);
        return max;
    }
    return (uint32_t)val;
}

/// \brief    parse AGA_MOCK_POWER_NA_FIELDS
/// \return   bit mask over k_mock_power_fields[]
static uint32_t
mock_watch_knob_na_mask_ (void)
{
    std::string name;
    uint32_t mask = 0;
    std::stringstream list;
    const char *env = std::getenv("AGA_MOCK_POWER_NA_FIELDS");
    const uint32_t num_fields =
        sizeof(k_mock_power_fields) / sizeof(k_mock_power_fields[0]);

    if (env == NULL) {
        return 0;
    }
    list.str(env);
    while (std::getline(list, name, ',')) {
        uint32_t i;

        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        for (i = 0; i < num_fields; i++) {
            if (name == k_mock_power_fields[i].name) {
                mask |= (1u << i);
                break;
            }
        }
        if ((i == num_fields) && !name.empty()) {
            AGA_TRACE_WARN("Ignoring unknown AGA_MOCK_POWER_NA_FIELDS field {}",
                           name.c_str());
        }
    }
    return mask;
}

/// \brief    mock watcher knobs, parsed on first use
/// \return   knobs
static const mock_watch_knobs_t *
mock_watch_knobs_ (void)
{
    static const mock_watch_knobs_t knobs = {
        mock_watch_knob_na_mask_(),
        mock_watch_knob_uint_("AGA_MOCK_WATCH_READ_DELAY_US",
                              AGA_MOCK_WATCH_READ_DELAY_US_MAX),
        mock_watch_knob_uint_("AGA_MOCK_WATCH_SWEEP_DELAY_MS",
                              AGA_MOCK_WATCH_SWEEP_DELAY_MS_MAX),
        (mock_watch_knob_uint_("AGA_MOCK_WATCH_TRACE_READS", 1) == 1),
    };

    return &knobs;
}

/// \brief    fill the POWER tier fields of one GPU with synthetic values
/// NOTE:
/// deterministic and monotonic per GPU: accumulation counter +1 per read,
/// energy += power x period, residency +1 every 10 reads, power
/// 300 + gpu + (read % 50) W, constant voltages, timestamps from
/// CLOCK_MONOTONIC. fields named in AGA_MOCK_POWER_NA_FIELDS read NA
/// \param[in]  gpu_idx      GPU index, below AGA_MAX_GPU
/// \param[in]  period_ms    cadence of the caller, for the energy integral
/// \param[out] fields       watch record whose POWER tier fields are filled
static void
mock_power_fill_ (uint32_t gpu_idx, uint32_t period_ms,
                  aga_gpu_watch_fields_t *fields)
{
    uint64_t n;
    uint64_t power;
    uint64_t energy;
    uint64_t mono_ns;
    uint32_t na_mask = mock_watch_knobs_()->na_mask;

    mono_ns = mock_mono_ns_();
    n = g_mock_power_reads[gpu_idx].fetch_add(1, std::memory_order_relaxed) + 1;
    power = 300 + gpu_idx + (n % 50);
    // W x ms = mJ, x 1000 = uJ
    energy = g_mock_power_energy[gpu_idx].fetch_add(power * period_ms * 1000,
                                                    std::memory_order_relaxed);
    fields->gpu_power_usage = power;
    fields->gfx_voltage = 800;
    fields->soc_voltage = 900;
    fields->mem_voltage = 1100;
    fields->energy_consumed = energy + (power * period_ms * 1000);
    fields->viol_current_acc_counter = n;
    fields->viol_proc_hot_residency_acc = n / 10;
    fields->viol_ppt_residency_acc = n / 10;
    fields->viol_socket_thermal_residency_acc = n / 10;
    fields->viol_vr_thermal_residency_acc = n / 10;
    fields->viol_hbm_thermal_residency_acc = n / 10;
    fields->firmware_timestamp = mono_ns / 10;
    fields->system_clock_counter = mono_ns;
    for (uint32_t i = 0; na_mask != 0; i++, na_mask >>= 1) {
        if (na_mask & 1) {
            fields->*k_mock_power_fields[i].field = UINT64_MAX;
        }
    }
}

/// \brief    fill the FAST tier fields of one GPU with synthetic values
/// NOTE:
/// GPU_CLOCK = 1000 + FAST sweep sequence; the rest are the mock's GPU stats
/// values. UBB node power is FAST (1 s floor) and every mock GPU is partition
/// 0, so it is read on every FAST sweep and carried forward in between
/// \param[in]  gpu_idx    GPU index
/// \param[out] fields     watch record whose FAST tier fields are filled
static void
mock_watch_fill_fast_ (uint32_t gpu_idx, aga_gpu_watch_fields_t *fields)
{
    uint64_t seq = g_mock_fast_seq;

    fields->gpu_clock = 1000 + seq;
    fields->memory_clock = 900;
    fields->gpu_temperature = 45 + gpu_idx;
    fields->memory_temperature = 50 + gpu_idx;
    fields->power_usage = 90 + gpu_idx;
    fields->avg_power = 90 + gpu_idx;
    fields->gpu_util = seq % 100;
    fields->umc_activity = 30;
    fields->mm_activity = 10;
    fields->vram_max_bandwidth = 3276800;
    fields->edge_temperature = 40 + gpu_idx;
    fields->pcie_replay_count = seq;
    fields->pcie_recovery_count = seq;
    fields->pcie_replay_rollover_count = seq;
    fields->pcie_nack_sent_count = seq;
    fields->pcie_nack_received_count = seq;
    fields->ubb_power = 2100 + (seq % 50);
    fields->hbm_temperature_count = AGA_GPU_MAX_HBM;
    fields->gfx_busy_inst_count = AGA_GPU_MAX_XCC;
    for (uint32_t i = 0; i < AGA_GPU_MAX_XCC; i++) {
        if (i < AGA_GPU_MAX_HBM) {
            fields->hbm_temperature[i] = 50 + i;
        }
        fields->gfx_busy_inst[i] = (seq + i) % 100;
    }
}

/// \brief    fill the SLOW tier fields of one GPU with synthetic values
/// NOTE:
/// ECC_CORRECT_TOTAL = SLOW sweep sequence; the rest are the mock's GPU
/// stats values
/// \param[in]  gpu_idx    GPU index
/// \param[out] fields     watch record whose SLOW tier fields are filled
static void
mock_watch_fill_slow_ (uint32_t gpu_idx, aga_gpu_watch_fields_t *fields)
{
    uint64_t seq = g_mock_slow_seq;

    fields->total_correctable_errors = seq;
    fields->total_uncorrectable_errors = 0;
    fields->total_deferred_errors = 0;
    fields->pcie_tx_usage = 1000 + seq;
    fields->pcie_rx_usage = 2000 + seq;
    fields->pcie_bandwidth = 315;
    fields->gpu_memory_usage = 1273;
    fields->gpu_total_memory = 196592;
    fields->total_vram = 196592;
    fields->total_visible_vram = 196592;
    fields->total_gtt = 128716;
    fields->used_visible_vram = 1273;
    fields->used_gtt = 20;
    fields->free_vram = 196592 - 1273;
    fields->free_visible_vram = 196592 - 1273;
    fields->free_gtt = 128716 - 20;
    fields->pcie_speed = 16;
    fields->pcie_max_speed = 32;
    fields->xgmi_neighbor0_tx_throughput = seq * 32;
    fields->xgmi_neighbor1_tx_throughput = seq * 32;
}

/// \brief    smi-watcher sweep of every mock GPU into the watch db
/// NOTE:
/// mirrors the amdsmi sweep: tiers not due carry forward, FAST is reset to
/// NA and refilled, POWER comes from the smi-power seqlock record while that
/// thread samples the GPU and is read here otherwise.
/// AGA_MOCK_WATCH_SWEEP_DELAY_MS sleeps per GPU, plus
/// AGA_MOCK_WATCH_SLOW_DELAY_MS per GPU on slow due ticks, emulating the
/// amdsmi FAST sweep and violation_status
/// \param[out] watch_db    db to be updated
/// \param[in]  plan        tiers due this tick
static void
mock_watch_sweep_ (aga_gpu_watch_db_t *watch_db,
                   const gpu_watch_tick_plan_t *plan)
{
    uint32_t fast_ms;
    aga_gpu_watch_fields_t *wi;
    uint32_t num_gpu = AGA_MOCK_NUM_GPU;
    uint32_t delay_ms = mock_watch_knobs_()->sweep_delay_ms;

    fast_ms = smi_watch_fast_period_ms();
    if (fast_ms < AGA_GPU_WATCH_FAST_TIER_MIN_MS) {
        fast_ms = AGA_GPU_WATCH_FAST_TIER_MIN_MS;
    }
    if (num_gpu > AGA_MAX_GPU) {
        num_gpu = AGA_MAX_GPU;
    }
    g_mock_fast_seq++;
    g_mock_trace_fast++;
    if (plan->slow_due) {
        g_mock_slow_seq++;
        g_mock_trace_slow++;
    }
    for (uint32_t gpu = 0; gpu < num_gpu; gpu++) {
        wi = &watch_db->watch_info[gpu];
        *wi = g_watch_rec[gpu];
        aga_gpu_watch_reset_fast_fields(wi);
        if (plan->power_by_watcher || !smi_watch_power_snapshot(gpu, wi)) {
            aga_gpu_watch_reset_power_fields(wi);
            mock_power_fill_(gpu, fast_ms, wi);
        }
        mock_watch_fill_fast_(gpu, wi);
        if (plan->slow_due) {
            mock_watch_fill_slow_(gpu, wi);
        }
        if (delay_ms) {
            usleep(delay_ms * 1000);
            if (plan->slow_due) {
                usleep(AGA_MOCK_WATCH_SLOW_DELAY_MS * 1000);
            }
        }
        g_watch_rec[gpu] = *wi;
    }
}

/// \brief    rebuild the power view from the subscribed watches and publish
///           it to the smi-power thread (smi-watcher thread only)
static void
mock_power_view_rebuild_ (void)
{
    gpu_entry *gpu;
    aga_obj_key_t key;
    gpu_watch_power_view_t::watch_t watch;
    std::shared_ptr<gpu_watch_power_view_t> view;
    // heap-allocated: aga_gpu_watch_info_t is large; only on (un)subscribe
    std::unique_ptr<aga_gpu_watch_info_t> info(new aga_gpu_watch_info_t());

    view = std::make_shared<gpu_watch_power_view_t>();
    for (auto& it : g_gpu_watch_subscriber_db.gpu_watch_map) {
        if (it.second.client_set.empty()) {
            continue;
        }
        key = it.first;
        memset(info.get(), 0, sizeof(aga_gpu_watch_info_t));
        if (aga_gpu_watch_read(&key, info.get()) != SDK_RET_OK) {
            continue;
        }
        watch = {};
        watch.key = key;
        for (uint32_t i = 0; i < info->spec.num_attrs; i++) {
            if ((smi_watch_attr_tier(info->spec.attr_id[i]) ==
                     GPU_WATCH_TIER_POWER) &&
                (watch.num_attrs < AGA_GPU_WATCH_POWER_ATTRS_MAX)) {
                watch.attr_id[watch.num_attrs++] = info->spec.attr_id[i];
            }
        }
        for (uint32_t g = 0; g < info->spec.num_gpu; g++) {
            gpu = gpu_db()->find(&info->spec.gpu[g]);
            if ((gpu != NULL) && (gpu->id() < AGA_MOCK_NUM_GPU) &&
                (gpu->id() < AGA_MAX_GPU)) {
                watch.gpu_key[watch.num_gpu] = info->spec.gpu[g];
                watch.gpu_idx[watch.num_gpu++] = gpu->id();
            }
        }
        if ((watch.num_attrs == 0) || (watch.num_gpu == 0)) {
            continue;
        }
        // every live subscriber gets a partial frame per GPU read
        for (auto client_ctxt : it.second.client_set) {
            if (!client_ctxt->write_failed.load(std::memory_order_acquire)) {
                watch.queues.push_back(client_ctxt->queue);
            }
        }
        for (uint32_t g = 0; g < watch.num_gpu; g++) {
            view->gpus.set(watch.gpu_idx[g]);
        }
        view->watches.push_back(watch);
    }
    AGA_TRACE_DEBUG("Power view rebuilt, {} watches, {} GPUs",
                    view->watches.size(), view->gpus.count());
    smi_watch_power_view_set(view);
}

/// \brief    add a subscriber's queue counters to the trace window
/// \param[in] ctxt     subscriber client context
/// \param[in] erase    forget the subscriber (it is being released)
static void
mock_watch_trace_sub_ (aga_gpu_watch_client_ctxt_t *ctxt, bool erase)
{
    uint32_t head;
    uint64_t dropped;
    auto it = g_mock_sub_mark.find(ctxt);

    if ((it == g_mock_sub_mark.end()) || !ctxt->queue) {
        return;
    }
    head = ctxt->queue->head.load(std::memory_order_acquire);
    dropped = ctxt->queue->dropped.load(std::memory_order_relaxed);
    // uint32 head wraps; the difference does not. one power frame per GPU
    // read, so frames ~ power ticks x watch GPUs
    g_mock_trace_frames += (uint32_t)(head - it->second.head);
    g_mock_trace_drops += dropped - it->second.dropped;
    if (erase) {
        g_mock_sub_mark.erase(it);
    } else {
        it->second.head = head;
        it->second.dropped = dropped;
    }
}

/// \brief    AGA_MOCK_WATCH_TRACE_READS: every 10 s, one INFO line with the
///           read and frame counts of the last 10 s (smi-watcher thread only)
/// NOTE:
/// drops is the subscribers' dropped count, which also counts an unsent full
/// frame replaced by a newer one (rare: one full frame per second)
static void
mock_watch_trace_ (void)
{
    uint64_t power;
    uint64_t now_ns;
    uint64_t missed;
    static uint64_t last_ns = 0;
    static uint64_t last_power = 0;
    static uint64_t last_missed = 0;

    if (!mock_watch_knobs_()->trace_reads) {
        return;
    }
    now_ns = mock_mono_ns_();
    if (last_ns == 0) {
        last_ns = now_ns;
        last_power = g_mock_power_ticks.load(std::memory_order_relaxed);
        last_missed = smi_watch_missed_ticks();
        return;
    }
    if ((now_ns - last_ns) < AGA_MOCK_WATCH_TRACE_NS) {
        return;
    }
    for (auto& it : g_mock_sub_mark) {
        mock_watch_trace_sub_(it.first, false);
    }
    power = g_mock_power_ticks.load(std::memory_order_relaxed);
    missed = smi_watch_missed_ticks();
    AGA_TRACE_INFO("mock watcher reads power={} fast={} slow={} full={} "
                   "frames={} drops={} overruns={}", power - last_power,
                   g_mock_trace_fast, g_mock_trace_slow, g_mock_trace_full,
                   g_mock_trace_frames, g_mock_trace_drops,
                   missed - last_missed);
    last_ns = now_ns;
    last_power = power;
    last_missed = missed;
    g_mock_trace_fast = 0;
    g_mock_trace_slow = 0;
    g_mock_trace_full = 0;
    g_mock_trace_frames = 0;
    g_mock_trace_drops = 0;
}

/// \brief    remove inactive gpu watch subscribers and release them
/// \param[in] subscribers    subscribers whose write failed
static void
mock_watch_cleanup_inactive_subscribers_ (
    vector<gpu_watch_subscriber_info_t>& subscribers)
{
    sdk_ret_t ret;
    set<aga_gpu_watch_client_ctxt_t *> client_set;

    // smi_watch_sub_reap lists a failed stream with every watch it is on, so
    // erasing the listed pairs leaves no watch pointing at a released context
    for (auto& subscriber : subscribers) {
        aga_task_spec_t task_spec = {};

        g_gpu_watch_subscriber_db.gpu_watch_map[subscriber.gpu_watch_id].
            client_set.erase(subscriber.client_ctxt);
        // one task per erased membership decrements its refcount
        task_spec.task = AGA_TASK_GPU_WATCH_SUBSCRIBE_DEL;
        task_spec.subscriber_spec.num_gpu_watch_ids = 1;
        task_spec.subscriber_spec.gpu_watch_ids[0] = subscriber.gpu_watch_id;
        ret = aga_task_create(&task_spec);
        if (unlikely(ret != SDK_RET_OK)) {
            AGA_TRACE_ERR("Failed to create task to decrement subscriber "
                          "count for GPU watch {}, client {}, client "
                          "ctxt {}", subscriber.gpu_watch_id.str(),
                          subscriber.client_ctxt->client.c_str(),
                          (void *)subscriber.client_ctxt);
        }
        client_set.insert(subscriber.client_ctxt);
    }
    // the smi-power thread must stop sampling for erased subscribers
    if (!subscribers.empty()) {
        mock_power_view_rebuild_();
    }
    for (auto client_ctxt : client_set) {
        AGA_TRACE_INFO("Signaling frontend gRPC thread to quit, client {}, "
                       "client ctxt {}, stream {}",
                       client_ctxt->client.c_str(), (void *)client_ctxt,
                       client_ctxt->stream);
        mock_watch_trace_sub_(client_ctxt, true);
        // wakeup the front end thread so it can exit; ctxt is freed by it
        smi_watch_sub_client_release(client_ctxt);
    }
}

/// \brief    remove failed subscribers and, when the fast tier is due,
///           enqueue a full frame to every subscriber
/// \param[in] fast_due      the fast tier was sampled this tick
/// \param[in] skip_power    leave the POWER tier attrs out of the full frames
static void
mock_watch_notify_subscribers_ (bool fast_due, bool skip_power)
{
    vector<gpu_watch_subscriber_info_t> failed_subscribers;

    // subscribers whose gRPC thread failed to write are removed first
    smi_watch_sub_reap(&g_gpu_watch_subscriber_db, &failed_subscribers);
    mock_watch_cleanup_inactive_subscribers_(failed_subscribers);
    if (!fast_due) {
        return;
    }
    // the full frames are only enqueued here; each subscriber's own gRPC
    // thread writes them
    smi_watch_notify_full(&g_gpu_watch_subscriber_db, skip_power);
    for (auto& it : g_gpu_watch_subscriber_db.gpu_watch_map) {
        for (auto client_ctxt : it.second.client_set) {
            if (!client_ctxt->write_failed.load(std::memory_order_acquire)) {
                g_mock_trace_full++;
            }
        }
    }
}

/// \brief    smi-watcher 1 s timer: tick plan, sweep, DB update task and
///           enqueue-only notify, as in amdsmi
/// \param[in] timer    watch timer
static void
mock_watch_timer_cb_ (sdk::event_thread::timer_t *timer)
{
    sdk_ret_t ret;
    gpu_watch_tick_plan_t plan;
    static aga_task_spec_t task_spec;

    mock_watch_trace_();
    // only start updating watch fields once at least one client has
    // subscribed to a watch group
    if (g_gpu_watch_subscriber_db.gpu_watch_map.empty()) {
        return;
    }
    smi_watch_tick_plan(&plan);
    if (!plan.fast_due) {
        // failed subscribers are still removed every tick
        mock_watch_notify_subscribers_(false, false);
        return;
    }
    // the task embeds the whole watch db, so it is preallocated;
    // aga_task_create() copies it
    mock_watch_sweep_(&task_spec.watch_db, &plan);
    task_spec.task = AGA_TASK_GPU_WATCH_DB_UPDATE;
    ret = aga_task_create(&task_spec);
    if (unlikely(ret != SDK_RET_OK)) {
        AGA_TRACE_ERR("Failed to create GPU watch db update task, err {}",
                      ret());
    }
    // POWER tier attrs are left out of the full frames while the smi-power
    // thread publishes them in partial frames
    mock_watch_notify_subscribers_(true, !plan.power_by_watcher);
}

/// \brief    process a gpu watch subscribe request (smi-watcher thread)
/// \param[in] args    subscribe request
/// \return   SDK_RET_OK or error code in case of failure
static sdk_ret_t
mock_watch_subscribe_ (aga_gpu_watch_subscribe_args_t *args)
{
    sdk_ret_t ret;
    uint32_t num_gpu = AGA_MOCK_NUM_GPU;

    if (num_gpu > AGA_MAX_GPU) {
        num_gpu = AGA_MAX_GPU;
    }
    // the subscriber's frame queue; the writer loop dereferences it, so
    // without it there is no subscriber
    ret = smi_watch_sub_attach(args->client_ctxt, num_gpu);
    if (unlikely(ret != SDK_RET_OK)) {
        return ret;
    }
    for (auto& gpu_watch_id : args->gpu_watch_ids) {
        AGA_TRACE_DEBUG("Rcvd GPU watch {} subscribe request, client {}, "
                        "client ctxt {}, stream {}", gpu_watch_id.str(),
                        args->client_ctxt->client.c_str(),
                        (void *)args->client_ctxt,
                        (void *)args->client_ctxt->stream);
        // creates the entry on the first subscriber; a set ignores repeats
        g_gpu_watch_subscriber_db.gpu_watch_map[gpu_watch_id].client_set.insert(
            args->client_ctxt);
    }
    g_mock_sub_mark[args->client_ctxt] = { 0, 0 };
    mock_power_view_rebuild_();
    return SDK_RET_OK;
}

/// \brief    IPC handler of gpu watch subscribe requests
/// \param[in] msg     received IPC message
/// \param[in] ctxt    opaque context (unused)
static void
mock_watch_subscribe_ipc_cb_ (sdk::ipc::ipc_msg_ptr msg, const void *ctxt)
{
    sdk_ret_t ret;
    aga_gpu_watch_subscribe_args_t *args;

    args = *(aga_gpu_watch_subscribe_args_t **)msg->data();
    if (args == NULL) {
        AGA_TRACE_ERR("Ignoring NULL GPU watch subscribe request received");
        return;
    }
    ret = mock_watch_subscribe_(args);
    sdk::ipc::respond(msg, &ret, sizeof(ret));
}

static void
mock_watcher_thread_init_ (void *ctxt)
{
    static sdk::event_thread::timer_t watch_timer;

    // register for gpu watch subscribe messages
    sdk::ipc::reg_request_handler(AGA_IPC_MSG_ID_GPU_WATCH_SUBSCRIBE,
                                  mock_watch_subscribe_ipc_cb_, NULL);
    // start watch timer
    sdk::event_thread::timer_init(&watch_timer, mock_watch_timer_cb_,
                                  AGA_MOCK_WATCHER_START_DELAY,
                                  AGA_MOCK_WATCHER_INTERVAL);
    sdk::event_thread::timer_start(&watch_timer);
}

static void
mock_watcher_thread_exit_ (void *ctxt)
{
}

/// \brief    spawn the smi-watcher thread
/// \return   SDK_RET_OK or error code in case of failure
static sdk_ret_t
spawn_watcher_thread_ (void)
{
    g_watcher_thread =
        sdk::event_thread::event_thread::factory(
            "smi-watcher", AGA_THREAD_ID_WATCHER,
            sdk::lib::THREAD_ROLE_CONTROL, 0x0, mock_watcher_thread_init_,
            mock_watcher_thread_exit_, NULL, // message
            sdk::lib::thread::priority_by_role(sdk::lib::THREAD_ROLE_CONTROL),
            sdk::lib::thread::sched_policy_by_role(
                sdk::lib::THREAD_ROLE_CONTROL),
            (THREAD_YIELD_ENABLE | THREAD_SYNC_IPC_ENABLE));
    SDK_ASSERT_TRACE_RETURN((g_watcher_thread != NULL), SDK_RET_ERR,
                            "GPU watcher thread create failure");
    g_watcher_thread->start(NULL);
    return SDK_RET_OK;
}

sdk_ret_t
smi_teardown (void)
{
    // the smi-power thread goes first, before the smi-watcher that publishes
    // its power view
    smi_watch_power_thread_stop();
    if (g_watcher_thread) {
        g_watcher_thread->stop();
        g_watcher_thread->wait();
    }
    return SDK_RET_OK;
}

sdk_ret_t
smi_init (aga_api_init_params_t *init_params)
{
    // spawn event monitor thread
    spawn_event_monitor_thread();
    // spawn watcher thread
    spawn_watcher_thread_();
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_reset (aga_gpu_handle_t gpu_handle, aga_gpu_reset_type_t reset_type)
{
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_update (aga_gpu_handle_t gpu_handle,
                const aga_obj_key_t *gpu_key,
                aga_gpu_spec_t *spec,
                uint64_t upd_mask)
{
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_fill_device_topology (aga_gpu_handle_t gpu_handle,
                              const aga_obj_key_t *gpu_key,
                              aga_device_topology_info_t *info)
{
    uint32_t gpu_id;
    uint32_t cnt = 0;
    static std::string name = "GPU";

    // get linear GPU index from device name
    sscanf(info->device.name, "GPU%u", &gpu_id);
    for (uint32_t i = 0; i < AGA_MOCK_NUM_GPU; i++) {
        if (gpu_handle != gpu_get_handle(i)) {
            info->peer_device[cnt].peer_device.type = AGA_DEVICE_TYPE_GPU;
            strcpy(info->peer_device[cnt].peer_device.name,
                   (name + std::to_string(i)).c_str());
            info->peer_device[cnt].num_hops = 1;
            info->peer_device[cnt].connection.type = AGA_IO_LINK_TYPE_XGMI;
            info->peer_device[cnt].link_weight = 15 + (15 * ((i + gpu_id) % 5));
            info->peer_device[cnt].valid = true;
            cnt++;
        }
    }
    return SDK_RET_OK;
}

static inline sdk_ret_t
parse_uuid_to_key_and_handle (const std::string& uuid, aga_obj_key_t& key,
                              aga_gpu_handle_t& handle)
{
    uint32_t byte_val;
    uint64_t gpu_handle;
    std::string hex_str;

    // remove "-" from the uuid string
    for (char c : uuid) {
        if (c != '-') {
            hex_str += c;
        }
    }
    if (hex_str.size() < 32) {
        return SDK_RET_ERR;
    }

    // parse the uuid string and construct aga_obj_key_t
    for (uint32_t i = 0; i < OBJ_MAX_KEY_LEN; i++) {
        if (sscanf(hex_str.c_str() + (i * 2), "%2x", &byte_val) != 1) {
            AGA_TRACE_ERR("Invalid GPU UUID {} parsed", uuid.c_str());
            return SDK_RET_ERR;
        }
        key.id[i] = static_cast<char>(byte_val);
    }

    // compute GPU handle from the uuid
    gpu_handle = 0;

    std::string handle_str = hex_str.substr(0, 16);
    if (sscanf(handle_str.c_str(), "%16lx", &gpu_handle) != 1) {
        AGA_TRACE_ERR("Failed to generate GPU handle for GPU {}", uuid.c_str());
        return SDK_RET_ERR;
    }
    handle = aga_gpu_handle_t(gpu_handle);
    return SDK_RET_OK;
}

sdk_ret_t
smi_get_parent_gpu_uuid (aga_gpu_handle_t gpu_handle,
                         const aga_obj_key_t *gpu_key,
                         aga_obj_key_t *parent_key)
{
    *parent_key = g_gpu_map[gpu_handle].key;
    return SDK_RET_OK;
}

sdk_ret_t
parse_gpu_config_file (const char *cfg_file, uint32_t *num_gpu,
                       aga_gpu_profile_t *gpu)
{
    sdk_ret_t ret;
    gpu_cfg_t cfg;
    std::string uuid;
    uint32_t gpu_id = 0;
    boost::property_tree::ptree pt;
    std::string file_path(cfg_file);

    try {
        boost::property_tree::read_json(cfg_file, pt);

        g_num_gpu_mock = pt.get<uint32_t>("gpu_count");
        *num_gpu = g_num_gpu_mock;
        for (const auto& item : pt.get_child("gpu")) {
            uuid = item.second.get<std::string>("uuid");
            cfg.bdf = item.second.get<std::string>("bdf");
            cfg.gpu_id = gpu_id;
            // get aga_obj_key_t and handle from uuid string
            ret = parse_uuid_to_key_and_handle(uuid, cfg.key, cfg.handle);
            if (ret != SDK_RET_OK) {
                return ret;
            }
            // insert into a global map
            g_gpu_map[cfg.handle] = cfg;
            g_gpu_handles[gpu_id] = cfg.handle;
            gpu[gpu_id].handle = cfg.handle;
            gpu[gpu_id].key = cfg.key;
            gpu[gpu_id].id = cfg.gpu_id;
            gpu[gpu_id].partition_capable = true;
            gpu[gpu_id].compute_partition = AGA_GPU_COMPUTE_PARTITION_TYPE_SPX;
            gpu[gpu_id].memory_partition = AGA_GPU_MEMORY_PARTITION_TYPE_NPS1;
            // increment GPU id
            gpu_id++;
        }
    } catch (const std::exception& e) {
        AGA_TRACE_ERR("Unable to parse GPU config file {}", cfg_file);
        return SDK_RET_ERR;
    }
    return SDK_RET_OK;
}

sdk_ret_t
smi_discover_gpus (uint32_t *num_gpu, aga_gpu_profile_t *gpu)
{
    sdk_ret_t ret;
    gpu_cfg_t cfg;
    const char *platform, *cfg_file;
    // this function is called periodically by the device discovery thread; we
    // don't want to generate new GPUs each time this function is called
    static bool gpu_gen_completed = false;

     if (!num_gpu) {
        return SDK_RET_ERR;
    }

    // if env variable GPU_CONFIG_FILE is set, we get the number of GPUs, their
    // uuids and BDFs from it and derive the GPU handle from the uuid; this
    // supercedes PLATFORM env
    cfg_file = std::getenv("GPU_CONFIG_FILE");
    if (cfg_file != NULL) {
        ret = parse_gpu_config_file(cfg_file, num_gpu, gpu);
        if (ret == SDK_RET_OK) {
            return ret;
        }
    }

    // the number of GPUs depends on the platform being mocked; if the platform
    // is helios the number of GPUs will be 4 otherwise it will be 16 (default)
    platform = std::getenv("PLATFORM");
    if (platform != NULL) {
        if (strcmp(platform, "helios") == 0) {
            g_num_gpu_mock = 4;
        }
    }

    *num_gpu = AGA_MOCK_NUM_GPU;

    // generate unique ids for each GPU
    if (!gpu_gen_completed) {
        gpu_gen_unique_ids();
        gpu_gen_completed = true;
    }

    // set GPU ids
    for (uint32_t i = 0; i < *num_gpu; i++) {
        gpu[i].handle = gpu_get_handle(i);
        // set GPU uuids
        gpu[i].key = gpu_uuid(i, gpu_get_unique_id(i));
        // set GPU ids
        gpu[i].id = i;
        // set partition information
        gpu[i].partition_capable = true;
        gpu[i].compute_partition = AGA_GPU_COMPUTE_PARTITION_TYPE_SPX;
        gpu[i].memory_partition = AGA_GPU_MEMORY_PARTITION_TYPE_NPS1;
        // construct GPU config and add to map only once
        if (!gpu_gen_completed) {
            cfg.key = gpu[i].key;
            cfg.gpu_id = gpu[i].id;
            cfg.handle = gpu[i].handle;
            cfg.bdf = "0000:" + std::to_string(cfg.gpu_id + 1) + ":00.0";
            g_gpu_map[cfg.handle] = cfg;
        }
    }
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_get_bad_page_count (void *gpu_obj,
                            uint32_t *num_bad_pages)
{
    *num_bad_pages = 1;
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_get_bad_page_records (void *gpu_obj,
                              uint32_t num_bad_pages,
                              aga_gpu_bad_page_record_t *records)
{
    gpu_entry *gpu = (gpu_entry *)gpu_obj;

    records[0].key = gpu->key();
    records[0].page_address = 0x5c70ec;
    records[0].page_size = 4096;
    records[0].page_status = AGA_GPU_PAGE_STATUS_UNRESERVABLE;
    return SDK_RET_OK;
}

sdk_ret_t
smi_gpu_get_cper_entries (aga_gpu_handle_t gpu_handle,
                          const aga_obj_key_t *gpu_key,
                          aga_cper_severity_t severity, aga_cper_info_t *info)
{
    uint64_t handle_val;
    std::ostringstream oss;
    auto cper_entry = &info->cper_entry[info->num_cper_entry++];

    handle_val = (uint64_t)gpu_handle;
    oss << (handle_val % 8) + 1 << ":" << (handle_val + 5) % 8 + 1;
    cper_entry->record_id = oss.str();
    cper_entry->severity = AGA_CPER_SEVERITY_FATAL;
    cper_entry->revision = 256;

    oss.str("");
    oss << std::setfill('0') << "2025-09-" << std::setw(2) <<
        (handle_val % 31) + 1 << " 15:00:" << std::setw(2) << (handle_val % 60) + 1;
    cper_entry->timestamp = oss.str();
    cper_entry->notification_type = AGA_CPER_NOTIFICATION_TYPE_MCE;
    cper_entry->creator_id = "amdgpu";
    cper_entry->num_af_id = 1;
    cper_entry->af_id[0] = 30;
    return SDK_RET_OK;
}

sdk_ret_t
smi_watch_power_start (void)
{
    // power tier sampler, parked until a sub-second period is subscribed. it
    // only reads the GPUs of the power view, which holds discovered GPUs only
    return smi_watch_power_thread_start(AGA_MAX_GPU);
}

sdk_ret_t
smi_watch_period_check (uint32_t fast_ms)
{
    // the mock serves every valid period, sub-second ones included
    return SDK_RET_OK;
}

sdk_ret_t
smi_watch_power_read (uint32_t gpu_idx, aga_gpu_watch_fields_t *fields)
{
    uint64_t end_ns;
    // last GPU read, smi-power thread only: the thread reads the GPUs of a
    // tick in ascending order, so a GPU index not above it starts a tick
    static uint32_t last_gpu_idx = UINT32_MAX;
    uint32_t delay_us = mock_watch_knobs_()->read_delay_us;

    // the power view holds discovered GPUs only; the GPU count itself is
    // not read here, discovery may rewrite it while this thread runs
    if (gpu_idx >= AGA_MAX_GPU) {
        return SDK_RET_INVALID_ARG;
    }
    // only the smi-power thread calls this hook
    if (gpu_idx <= last_gpu_idx) {
        g_mock_power_ticks.fetch_add(1, std::memory_order_relaxed);
    }
    last_gpu_idx = gpu_idx;
    // AGA_MOCK_WATCH_READ_DELAY_US: a deterministically slow read, to force
    // overruns
    if (delay_us) {
        end_ns = mock_mono_ns_() + ((uint64_t)delay_us * 1000);
        while (mock_mono_ns_() < end_ns) {
        }
    }
    mock_power_fill_(gpu_idx, smi_watch_fast_period_ms(), fields);
    return SDK_RET_OK;
}

}    // namespace aga
