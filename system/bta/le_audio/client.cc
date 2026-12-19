/*
 * Copyright 2021 HIMSA II K/S - www.himsa.com. Represented by EHIMA -
 * www.ehima.com
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <base/functional/bind.h>
#include <base/strings/string_number_conversions.h>
#include <bluetooth/log.h>
#include <bluetooth/sysprop.h>
#include <bluetooth/types/address.h>
#include <bluetooth/types/bt_transport.h>
#include <bluetooth/types/hci_role.h>
#include <bluetooth/types/string_helpers.h>
#include <bluetooth/types/uuid.h>
#include <com_android_bluetooth_flags.h>
#include <stdio.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

#include "audio_context_type_manager.h"
#include "audio_hal_client/audio_hal_client.h"
#include "audio_hal_interface/le_audio_software.h"
#include "bta/csis/csis_types.h"
#include "bta/include/bta_vap_server_api.h"
#include "bta_csis_api.h"
#include "bta_gatt_api.h"
#include "bta_gatt_queue.h"
#include "bta_groups.h"
#include "bta_le_audio_api.h"
#include "bta_le_audio_broadcaster_api.h"
#include "btif/include/btif_profile_storage.h"
#include "btif/include/btif_storage.h"
#include "client_parser.h"
#include "codec_interface.h"
#include "codec_manager.h"
#include "common/le_conn_params.h"
#include "common/time_util.h"
#include "config_id_manager.h"
#include "content_control_id_keeper.h"
#include "devices.h"
#include "gmap_client.h"
#include "gmap_server.h"
#include "hardware/bt_le_audio.h"
#include "hci/controller.h"
#include "include/hardware/bt_gmap.h"
#include "internal_include/bt_trace.h"
#include "internal_include/stack_config.h"
#include "le_audio/device_groups.h"
#include "le_audio/iso_update_policy.h"
#include "le_audio/le_audio_log_history.h"
#include "le_audio_health_status.h"
#include "le_audio_set_configuration_provider.h"
#include "le_audio_types.h"
#include "le_audio_utils.h"
#include "main/shim/entry.h"
#include "metrics_collector.h"
#include "osi/include/alarm.h"
#include "osi/include/osi.h"
#include "stack/gatt/gatt_int.h"
#include "stack/include/acl_api.h"
#include "stack/include/bt_types.h"
#include "stack/include/btm_api_types.h"
#include "stack/include/btm_ble_api_types.h"
#include "stack/include/btm_client_interface.h"
#include "stack/include/btm_iso_api.h"
#include "stack/include/btm_iso_api_types.h"
#include "stack/include/btm_sec_api.h"
#include "stack/include/btm_sec_api_types.h"
#include "stack/include/btm_status.h"
#include "stack/include/gatt_api.h"
#include "stack/include/gatt_database.h"
#include "stack/include/gattdefs.h"
#include "stack/include/hci_error_code.h"
#include "stack/include/l2cap_interface.h"
#include "stack/include/main_thread.h"
#include "stack/include/stack_le_connection.h"
#include "state_machine.h"
#include "storage_helper.h"

#ifdef TARGET_FLOSS
#include <audio_hal_interface/audio_linux.h>
#else
#include <hardware/audio.h>
#endif  // TARGET_FLOSS

using bluetooth::Uuid;
using bluetooth::common::ToString;
using bluetooth::groups::DeviceGroups;
using bluetooth::groups::DeviceGroupsCallbacks;
using bluetooth::hci::IsoManager;
using bluetooth::hci::iso_manager::add_cig_config_cmpl_evt;
using bluetooth::hci::iso_manager::cig_create_cmpl_evt;
using bluetooth::hci::iso_manager::cig_remove_cmpl_evt;
using bluetooth::hci::iso_manager::CigCallbacks;
using bluetooth::hci::iso_manager::IsoClientHandle;
using bluetooth::hci::iso_manager::IsoManagerCallbacks;
using bluetooth::hci::iso_manager::kInvalidIsoClientHandle;
using bluetooth::hci::iso_manager::VscCallback;
using bluetooth::le_audio::CodecManager;
using bluetooth::le_audio::ConfigIdManager;
using bluetooth::le_audio::ConnectionState;
using bluetooth::le_audio::ContentControlIdKeeper;
using bluetooth::le_audio::DeviceConnectState;
using bluetooth::le_audio::DsaMode;
using bluetooth::le_audio::DsaModes;
using bluetooth::le_audio::GmapClient;
using bluetooth::le_audio::GmapServer;
using bluetooth::le_audio::GroupNodeStatus;
using bluetooth::le_audio::GroupStatus;
using bluetooth::le_audio::GroupStreamStatus;
using bluetooth::le_audio::IsoUpdatePolicy;
using bluetooth::le_audio::kUpdatePacketSequenceNumberUninitialized;
using bluetooth::le_audio::LeAudioCodecConfiguration;
using bluetooth::le_audio::LeAudioDevice;
using bluetooth::le_audio::LeAudioDeviceGroup;
using bluetooth::le_audio::LeAudioDeviceGroups;
using bluetooth::le_audio::LeAudioDevices;
using bluetooth::le_audio::LeAudioGroupStateMachine;
using bluetooth::le_audio::LeAudioHealthBasedAction;
using bluetooth::le_audio::LeAudioHealthDeviceStatType;
using bluetooth::le_audio::LeAudioHealthGroupStatType;
using bluetooth::le_audio::LeAudioHealthStatus;
using bluetooth::le_audio::LeAudioRecommendationActionCb;
using bluetooth::le_audio::LeAudioSinkAudioHalClient;
using bluetooth::le_audio::LeAudioSourceAudioHalClient;
using bluetooth::le_audio::StateMachineInvalidStatus;
using bluetooth::le_audio::SubrateState;
using bluetooth::le_audio::UnicastMonitorModeStatus;
using bluetooth::le_audio::types::ase;
using bluetooth::le_audio::types::AseState;
using bluetooth::le_audio::types::AudioContexts;
using bluetooth::le_audio::types::AudioLocations;
using bluetooth::le_audio::types::BidirectionalPair;
using bluetooth::le_audio::types::DataPathState;
using bluetooth::le_audio::types::hdl_pair;
using bluetooth::le_audio::types::kLeAudioContextAllRemoteSource;
using bluetooth::le_audio::types::kLeAudioContextAllTypesArray;
using bluetooth::le_audio::types::LeAudioContextType;
using bluetooth::le_audio::types::PublishedAudioCapabilities;
using bluetooth::le_audio::utils::AudioDeviceActiveSpeedTracker;
using bluetooth::le_audio::utils::StreamSpeedTracker;
using bluetooth::le_audio::utils::GetAudioContextsFromSourceMetadata;
using bluetooth::stack::APP_ID_INVALID;

using namespace bluetooth;

/* Enums */
enum class AudioReconfigurationResult {
  RECONFIGURATION_NEEDED = 0x00,
  RECONFIGURATION_NOT_NEEDED,
  RECONFIGURATION_NOT_POSSIBLE,
  RECONFIGURATION_BY_HAL,
};

enum class AudioState {
  IDLE = 0x00,
  READY_TO_START,
  STARTED,
  READY_TO_RELEASE,
  RELEASING,
  ISO_PARAMETER_UPDATE_TRANSITION,
};

static std::ostream& operator<<(std::ostream& os, const AudioReconfigurationResult& state) {
  switch (state) {
    case AudioReconfigurationResult::RECONFIGURATION_NEEDED:
      os << "RECONFIGURATION_NEEDED";
      break;
    case AudioReconfigurationResult::RECONFIGURATION_NOT_NEEDED:
      os << "RECONFIGURATION_NOT_NEEDED";
      break;
    case AudioReconfigurationResult::RECONFIGURATION_NOT_POSSIBLE:
      os << "RECONFIGRATION_NOT_POSSIBLE";
      break;
    case AudioReconfigurationResult::RECONFIGURATION_BY_HAL:
      os << "RECONFIGURATION_BY_HAL";
      break;
    default:
      os << "UNKNOWN";
      break;
  }
  return os;
}

static std::ostream& operator<<(std::ostream& os, const AudioState& audio_state) {
  switch (audio_state) {
    case AudioState::IDLE:
      os << "IDLE";
      break;
    case AudioState::READY_TO_START:
      os << "READY_TO_START";
      break;
    case AudioState::STARTED:
      os << "STARTED";
      break;
    case AudioState::READY_TO_RELEASE:
      os << "READY_TO_RELEASE";
      break;
    case AudioState::RELEASING:
      os << "RELEASING";
      break;
    case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
      os << "ISO_PARAMETER_UPDATE_TRANSITION";
      break;
    default:
      os << "UNKNOWN";
      break;
  }
  return os;
}

namespace std {
template <>
struct formatter<AudioState> : ostream_formatter {};
}  // namespace std

namespace {
extern const tBTA_GATTC_CBACK le_audio_gattc_callbacks;

static void le_audio_health_status_callback(const RawAddress& addr, int group_id,
                                            LeAudioHealthBasedAction action);

class LeAudioClientImpl;
LeAudioClientImpl* instance;
std::mutex instance_mutex;
LeAudioSourceAudioHalClient::Callbacks* audioSinkReceiver;
LeAudioSinkAudioHalClient::Callbacks* audioSourceReceiver;
VscCallback* stateMachineVscHciCallback;
LeAudioGroupStateMachine::Callbacks* stateMachineCallbacks;
DeviceGroupsCallbacks* device_group_callbacks;
LeAudioIsoDataCallback* iso_data_callback;
IsoManagerCallbacks* iso_manager_callbacks;
acl_client_callback_s* aclClientCallbacks;

#ifdef __ANDROID__
/* System Property to indicate if the dual mode audio feature is enabled */
static const std::string kIsDualModeAudioEnabledProperty =
        "persist.bluetooth.enable_dual_mode_audio";
#endif

constexpr uint16_t HCI_VS_QBCE_OCF                      = 0xFC51;
constexpr uint8_t  LTV_TYPE_VS_METADATA                 = 0xFF;
constexpr uint8_t  LTV_TYPE_VS_METADATA_FE              = 0xFE;

constexpr uint8_t  LTV_TYPE_MIN_FT                      = 0X00;
constexpr uint8_t  LTV_TYPE_MIN_BIT_RATE                = 0X01;
constexpr uint8_t  LTV_TYPE_MIN_MAX_ERROR_RESILIENCE    = 0X02;
constexpr uint8_t  LTV_TYPE_LATENCY_MODE                = 0X03;
constexpr uint8_t  LTV_TYPE_MAX_FT                      = 0X04;

constexpr uint8_t  LTV_LEN_MIN_FT                       = 0X01;
constexpr uint8_t  LTV_LEN_MIN_BIT_RATE                 = 0X01;
constexpr uint8_t  LTV_LEN_MIN_MAX_ERROR_RESILIENCE     = 0X01;
constexpr uint8_t  LTV_LEN_LATENCY_MODE                 = 0X01;
constexpr uint8_t  LTV_LEN_MAX_FT                       = 0X01;

constexpr uint8_t  ENCODER_LIMITS_SUB_OP                = 0x24;
constexpr size_t   ENCODER_LIMITS_PARAMS_SIZE           = 5;

constexpr uint8_t  IN_CALL_TRUE_UPDATE_FROM_BT_APP      = 0x01;
constexpr uint8_t  IN_CALL_UPDATE_METADATA_FROM_BT_HAL  = 0x02;
constexpr uint8_t  IN_CALL_UPDATE_FROM_BT_APP_AND_BT_HAL= 0x03;

typedef struct {
  uint8_t cig_id;
  uint8_t cis_id;
  std::vector<uint8_t> encoder_params;
  uint8_t encoder_mode;
} tBTM_BLE_SET_ENCODER_LIMITS_PARAM;

uint8_t* PrepareSetEncoderLimitsPayload(tBTM_BLE_SET_ENCODER_LIMITS_PARAM *params,
                                        uint8_t *length, uint8_t *p) {
  uint8_t param_len = 0;
  uint8_t size = params->encoder_params.size();
  uint8_t num_limits = (size == 0) ? 1 : size;
  UINT8_TO_STREAM(p, ENCODER_LIMITS_SUB_OP); //sub-opcode
  param_len++;
  UINT8_TO_STREAM(p, params->cig_id);
  param_len++;
  UINT8_TO_STREAM(p, params->cis_id);
  param_len++;
  UINT8_TO_STREAM(p, num_limits); //numlimits
  param_len++;
  UINT8_TO_STREAM(p, LTV_TYPE_MIN_FT);
  param_len++;
  UINT8_TO_STREAM(p, LTV_LEN_MIN_FT);
  param_len++;
  UINT8_TO_STREAM(p, params->encoder_params[0]);
  param_len++;
  UINT8_TO_STREAM(p, LTV_TYPE_MIN_BIT_RATE);
  param_len++;
  UINT8_TO_STREAM(p, LTV_LEN_MIN_BIT_RATE);
  param_len++;
  UINT8_TO_STREAM(p, params->encoder_params[2]);
  param_len++;
  UINT8_TO_STREAM(p, LTV_TYPE_MIN_MAX_ERROR_RESILIENCE);
  param_len++;
  UINT8_TO_STREAM(p, LTV_LEN_MIN_MAX_ERROR_RESILIENCE);
  param_len++;
  UINT8_TO_STREAM(p, params->encoder_params[3]);
  param_len++;
  UINT8_TO_STREAM(p, LTV_TYPE_LATENCY_MODE);
  param_len++;
  UINT8_TO_STREAM(p, LTV_LEN_LATENCY_MODE);
  param_len++;
  UINT8_TO_STREAM(p, params->encoder_params[4]);
  param_len++;
  UINT8_TO_STREAM(p, LTV_TYPE_MAX_FT);
  param_len++;
  UINT8_TO_STREAM(p, LTV_LEN_MAX_FT);
  param_len++;
  UINT8_TO_STREAM(p, params->encoder_params[1]);
  param_len++;
  *length = param_len;
  return p;
}

void UpdateEncoderParams(uint8_t cig_id, uint8_t cis_id,
                                 std::vector<uint8_t> encoder_limit_params) {
  if (encoder_limit_params.size() < ENCODER_LIMITS_PARAMS_SIZE) {
    log::warn("Not enough encoder parameters: {}", encoder_limit_params.size());
    return;
  }

  tBTM_BLE_SET_ENCODER_LIMITS_PARAM encoder_params = {
                                       .cig_id = cig_id,
                                       .cis_id = cis_id,
                                       .encoder_params = encoder_limit_params};
    uint8_t length = 0;
    uint8_t size = 1;
    if (encoder_params.encoder_params.size())
      size = encoder_params.encoder_params.size();
    uint16_t len = 4 + size * 3;
    uint8_t param_arr[len];
    uint8_t *param = param_arr;
    PrepareSetEncoderLimitsPayload(&encoder_params, &length, param);
    bluetooth::legacy::hci::GetInterface().SendVendorSpecificCmd(HCI_VS_QBCE_OCF, length, param,
                                                                 NULL);
}

/*
 * Coordinatet Set Identification Profile (CSIP) based on CSIP 1.0
 * and Coordinatet Set Identification Service (CSIS) 1.0
 *
 * CSIP allows to organize audio servers into sets e.g. Stereo Set, 5.1 Set
 * and speed up connecting it.
 *
 * Since leaudio has already grouping API it was decided to integrate here CSIS
 * and allow it to group devices semi-automatically.
 *
 * Flow:
 * If connected device contains CSIS services, and it is included into CAP
 * service, implementation marks device as a set member and waits for the
 * bta/csis to learn about groups and notify implementation about assigned
 * group id.
 *
 */
/* LeAudioClientImpl class represents main implementation class for le audio
 * feature in stack. This class implements GATT, le audio and ISO related parts.
 *
 * This class is represented in single instance and manages a group of devices,
 * and devices. All devices calls back static method from it and are dispatched
 * to target receivers (e.g. ASEs, devices).
 *
 * This instance also implements a LeAudioClient which is a upper layer API.
 * Also LeAudioClientCallbacks are callbacks for upper layer.
 *
 * This class may be bonded with Test socket which allows to drive an instance
 * for test purposes.
 */
class LeAudioClientImpl : public LeAudioClient {
public:
  IsoClientHandle iso_client_handle_ = kInvalidIsoClientHandle;

  ~LeAudioClientImpl() override {
    if (iso_client_handle_ != kInvalidIsoClientHandle) {
      IsoManager::GetInstance()->DeregisterCallbacks(iso_client_handle_);
    }
    alarm_free(close_vbc_timeout_);
    alarm_free(disable_timer_);
    alarm_free(suspend_timeout_);
    alarm_free(reconfiguration_timeout_);
    alarm_free(multi_read_quirk_timer_);
  }

  LeAudioClientImpl(bluetooth::le_audio::LeAudioClientCallbacks* callbacks,
                    LeAudioGroupStateMachine::Callbacks* state_machine_callbacks,
                    IsoManagerCallbacks* iso_manager_callbacks)
      : app_id_(0),
        callbacks_(callbacks),
        active_group_id_(bluetooth::groups::kGroupUnknown),
        configuration_context_type_(LeAudioContextType::UNINITIALIZED),
        in_call_metadata_context_types_({.sink = AudioContexts(), .source = AudioContexts()}),
        local_metadata_context_types_({.sink = AudioContexts(), .source = AudioContexts()}),
        is_src_metadata_updated_before_resume_(false),
        audio_receiver_state_(AudioState::IDLE),
        audio_sender_state_(AudioState::IDLE),
        in_call_(false),
        in_voip_call_(false),
        sink_monitor_mode_(false),
        sink_monitor_notified_status_(std::nullopt),
        source_monitor_mode_(false),
        source_monitor_notified_status_(std::nullopt),
        defer_notify_inactive_until_stop_(false),
        defer_notify_active_until_stop_(false),
        defer_sink_suspend_ack_until_stop_(false),
        defer_source_suspend_ack_until_stop_(false),
        is_local_sink_metadata_available_(false),
        track_in_call_update_(0),
        defer_reconfig_complete_update_(false),
        defer_call_reconfig_(false),
        defer_media_reconfig_(false),
        le_audio_source_hal_client_(nullptr),
        le_audio_sink_hal_client_(nullptr),
        close_vbc_timeout_(alarm_new("LeAudioCloseVbcTimeout")),
        suspend_timeout_(alarm_new("LeAudioSuspendTimeout")),
        reconfiguration_timeout_(alarm_new("LeAudioReconfigurationTimeout")),
        disable_timer_(alarm_new("LeAudioDisableTimer")),
        multi_read_quirk_timer_(alarm_new("LeAudioMultiReadQuirkTimer")) {
    iso_client_handle_ = IsoManager::GetInstance()->RegisterCallbacks(*iso_manager_callbacks);
    LeAudioGroupStateMachine::Initialize(state_machine_callbacks, iso_client_handle_);
    groupStateMachine_ = LeAudioGroupStateMachine::Get();

    audioContextTypeManager_ = bluetooth::le_audio::AudioContextTypeManager::Get();

    log::info("Loading health status module");
    leAudioHealthStatus_ = LeAudioHealthStatus::Get();
    leAudioHealthStatus_->RegisterCallback(base::BindRepeating(le_audio_health_status_callback));

    app_id_ = BTA_GATTC_AppRegister("le_audio", &le_audio_gattc_callbacks, true);
    if (app_id_ == APP_ID_INVALID) {
      bluetooth::log::fatal("Can't start LeAudio profile - no gatt clients left!");
      return;
    }

    DeviceGroups::Initialize(device_group_callbacks);
  }

  /* Helper function for updating local and in_call context metadata (if in call) for a specific
   * direction */
  void UpdateLocalMetadataContextTypes(const AudioContexts& contexts, uint8_t direction) {
    /* Update cached fallback contexts */
    if (IsInCall()) {
      if (com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization()) {
        auto after_call_fallback_contexts = contexts;
        after_call_fallback_contexts.unset(LeAudioContextType::CONVERSATIONAL);
        after_call_fallback_contexts.unset(LeAudioContextType::RINGTONE);
        if (after_call_fallback_contexts.any()) {
          in_call_metadata_context_types_.get(direction) = after_call_fallback_contexts;
        }
      } else {
        in_call_metadata_context_types_.get(direction) = contexts;
      }
    }

    local_metadata_context_types_.get(direction) = contexts;
  }

  /* Helper function for update source local and in_call context metadata (if in call) */
  inline void UpdateSourceLocalMetadataContextTypes(const AudioContexts& contexts) {
    UpdateLocalMetadataContextTypes(contexts, bluetooth::le_audio::types::kLeAudioDirectionSource);
  }

  /* Helper function for update sink local and in_call context metadata (if in call) */
  inline void UpdateSinkLocalMetadataContextTypes(const AudioContexts& contexts) {
    UpdateLocalMetadataContextTypes(contexts, bluetooth::le_audio::types::kLeAudioDirectionSink);
  }

  void setConfigurationContextType(LeAudioContextType context_type) {
    log::debug("{} -> {}", common::ToString(configuration_context_type_),
               common::ToString(context_type));
    configuration_context_type_ = context_type;
  }

  bool isDynamicDirectionsEnabled(LeAudioDeviceGroup* group) {
    if (group == nullptr) {
      log::debug("Not valid group");
      return false;
    }

    if (com_android_bluetooth_flags_leaudio_dynamic_direction_opening_by_default()) {
      return true;
    }

    // Enable dynamic direction opening for PTS tests even if GMAP is not supported
    bool dynamic_direction_opening_test =
            android::sysprop::bluetooth::LeAudio::is_dynamic_direction_opening_supported_test()
                    .value_or(false);
    if (dynamic_direction_opening_test) {
      log::info("leaudio_dynamic_direction_opening is enabled for PTS tests.");
      return true;
    }

    log::debug("is enabled: {}", group->IsGmapEnabled());
    return group->IsGmapEnabled();
  }

  uint8_t get_remote_directions_for_context_type_manager(uint8_t remote_direction) {
    /* This is a helper function for a workaround on Audio HALs which does not support
     * clearing metadata. This happens on the Decoding session mostly which leads to create
     * bidirectional stream instead of unidirectional. This also leads to quality drop as
     * bidirectional stream uses LIVE context in most of cases.
     *
     * There is already flag indicating that Audio HAL has mentioned issue. This function helps
     * to generate remote_directions for which client.cc shall ask audio_context_type_manager when
     * asking for the configuration.
     *
     * Audio context type manager usually should look into both directions, but for this special
     * case, remote_directions are limited when there is no phone call and decoding session is not
     * resumed.
     */
    /*
    if (!audio_hal_is_capable_to_send_empty_metadata_ &&
        audio_receiver_state_ == AudioState::IDLE && !IsInVoipOrRegularCall() &&
        !audioContextTypeManager_->IsInVoiceAssistant()) {
      return remote_direction;
    }
    */
    return bluetooth::le_audio::types::kLeAudioDirectionBoth;
  }

  void ReconfigureAfterVbcClose(bool audio_hal_check_in_progress = false) {
    log::debug(
            "VBC close timeout, configuration_context_type_:{}, audio_receiver_state_: {}, "
            "audio_hal_check_in_progress: {}, audio_hal_is_capable_to_send_empty_metadata_: {}",
            ToString(configuration_context_type_), ToString(audio_receiver_state_),
            audio_hal_check_in_progress, audio_hal_is_capable_to_send_empty_metadata_);

    if (audio_receiver_state_ != AudioState::STARTED) {
      log::debug("Do not reconfigure - audio receiver state is not STARTED");
      return;
    }

    auto group = aseGroups_.FindById(active_group_id_);

    /* Workaround warning.
     * When Audio HAL is not capable to clear metadata when audio track is closed,
     * stack needs to handle it by its own.
     * We reuse voice back channel timeout to conclude that Local Sink direction will
     * not be used.
     */

    if (audio_hal_check_in_progress) {
      /* This is done only once in the very first sink metadata update.
       * If the timeout fired, it means that Audio HAL did not start the stream and also
       * did not clear metadata */
      audio_hal_is_capable_to_send_empty_metadata_ = false;
    }

      if (audio_hal_is_capable_to_send_empty_metadata_) {
        std::vector<record_track_metadata_v7> empty_tracks = {};
        audioContextTypeManager_->SetDecodingSessionMetadata(empty_tracks);

      if (group) {
        log::debug("Reconfigure after VBC close, group_id: {}", active_group_id_);
        auto [_, remote_metadata] = audioContextTypeManager_->GetAudioContextsForTheGroup(
                group, get_remote_directions_for_context_type_manager(
                               bluetooth::le_audio::types::kLeAudioDirectionSink));
        // Note in the config we are having remote directions, this is why it is oposite.
        local_metadata_context_types_.sink = remote_metadata.source;
      }
    }

    if (IsInVoipCall()) {
      SetInVoipCall(false);
    }

    if (!group) {
      log::error("Invalid group: {}", active_group_id_);
      return;
    }

    /* Reconfiguration to non requiring source scenario */
    notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);

    /* Test the existing metadata against the recent availability */
    local_metadata_context_types_.source &=
            group->GetAvailableContexts(bluetooth::le_audio::types::kLeAudioDirectionSink);
    if (local_metadata_context_types_.source.none()) {
      log::warn("invalid/unknown context metadata, using 'MEDIA' instead");
      local_metadata_context_types_.source = AudioContexts(LeAudioContextType::MEDIA);
    }

    /* Choose the right configuration context */
    auto new_configuration_context =
            ChooseConfigurationContextType(local_metadata_context_types_.source);

    BidirectionalPair<AudioContexts> remote_metadata;
    std::tie(new_configuration_context, remote_metadata) =
            audioContextTypeManager_->GetAudioContextsForTheGroup(
                    group, get_remote_directions_for_context_type_manager(
                                   bluetooth::le_audio::types::kLeAudioDirectionSink));

    if (isDynamicDirectionsEnabled(group)) {
      /* Check if current configuration actually  */
      auto directions = group->GetDirectionSupport(new_configuration_context);
      bool is_bidirectional = directions.sink && directions.source;
      log::info("group_id: {}, {} is bidirectional: {}", group->group_id_,
                common::ToString(new_configuration_context), is_bidirectional);

      if (is_bidirectional) {
        groupStateMachine_->DisableStreamingDirection(
                group, bluetooth::le_audio::types::kLeAudioDirectionSource);
        return;
      }
    }

    log::verbose("new_configuration_context= {}", ToString(new_configuration_context));
    ReconfigureOrUpdateMetadata(group, new_configuration_context, remote_metadata);
  }

  void StartVbcCloseTimeout(bool audio_hal_check_in_progress = false) {
    if (audioContextTypeManager_->IsInVoiceAssistant()) {
      log::debug("Voice Assistant is active, skip VBC close timeout scheduling");
      return;
    }

    if (alarm_is_scheduled(close_vbc_timeout_)) {
      StopVbcCloseTimeout();
    }

    static const uint64_t timeoutMs = 2000;
    log::debug("Start VBC close timeout with {} ms", timeoutMs);

    alarm_set_on_mloop(
            close_vbc_timeout_, timeoutMs,
            [](void* data) {
              if (instance) {
                bool audio_hal_check_in_progress = (PTR_TO_INT(data) != 0);
                log::debug("Reconfigure after VBC close: audio_hal_check_in_progress: {}",
                           audio_hal_check_in_progress);
                instance->ReconfigureAfterVbcClose(audio_hal_check_in_progress);
              }
            },
            INT_TO_PTR(audio_hal_check_in_progress));
  }

  void StopVbcCloseTimeout() {
    if (alarm_is_scheduled(close_vbc_timeout_)) {
      log::debug("Cancel VBC close timeout");
      alarm_cancel(close_vbc_timeout_);
    }
  }

  bool IsReconfigurationTimeoutRunning(
          int group_id, uint8_t direction = bluetooth::le_audio::types::kLeAudioDirectionBoth) {
    if (alarm_is_scheduled(reconfiguration_timeout_)) {
      log::verbose(" is {} group_id: {}, to check: {}, scheduled: {}",
                   group_id == reconfiguration_group_ ? "running" : " not running", group_id,
                   direction, reconfiguration_local_directions_);
      return group_id == reconfiguration_group_ && (direction & reconfiguration_local_directions_);
    }
    return false;
  }

  void StartReconfigurationTimeout(int group_id) {
    log::debug("group_id: {}", group_id);

    /* This is called when Reconfiguration has been completed. This function starts
     * timer which is a guard for unwanted reconfiguration which might happen when Audio HAL
     * is sending to Bluetooth stack multiple metadata updates and suspends/resume commands.
     * What we want to achieve with this timeout, that BT stack will resume the stream with
     * configuration picked up when ReconfigurationComplete command was sent out to Audio HAL.
     */

    if (alarm_is_scheduled(reconfiguration_timeout_)) {
      log::info("Is already running for group {}", reconfiguration_group_);
      return;
    }

    auto group = aseGroups_.FindById(group_id);
    if (group == nullptr) {
      log::warn("This shall not happen, group_id: {} is not available.", group_id);
      return;
    }

    if (group->IsDirectionAvailableForConfiguration(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSink)) {
      reconfiguration_local_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSource;
    }
    if (group->IsDirectionAvailableForConfiguration(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSource)) {
      reconfiguration_local_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSink;
    }

    log::verbose("reconfiguration_local_directions_ : {}", reconfiguration_local_directions_);

    reconfiguration_group_ = group_id;
    alarm_set_on_mloop(
            reconfiguration_timeout_, kAudioReconfigurationTimeoutMs,
            [](void* data) {
              if (instance) {
                instance->StopReconfigurationTimeout(
                        PTR_TO_INT(data), bluetooth::le_audio::types::kLeAudioDirectionBoth);
              }
            },
            INT_TO_PTR(group_id));
  }

  void StopReconfigurationTimeout(int group_id, uint8_t local_direction) {
    log::debug("group_id: {}, local_direction {}, reconfiguration directions {}", group_id,
               local_direction, reconfiguration_local_directions_);

    reconfiguration_local_directions_ &= ~local_direction;

    if (reconfiguration_local_directions_ != 0) {
      log::verbose("Wait for remaining directions: {} ", reconfiguration_local_directions_);
      return;
    }

    if (alarm_is_scheduled(reconfiguration_timeout_)) {
      log::debug("Canceling for group_id {}", reconfiguration_group_);
      alarm_cancel(reconfiguration_timeout_);
    }
    reconfiguration_group_ = bluetooth::groups::kGroupUnknown;

    /* Update local metadata context types if they changed during the reconfiguration process. */
    if (com_android_bluetooth_flags_leaudio_update_metadata_after_reconfiguration_finishes()) {
      auto group = aseGroups_.FindById(group_id);
      if (group) {
        auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
                group, bluetooth::le_audio::types::kLeAudioDirectionBoth);
        if (local_metadata_context_types_.source != config.second.sink) {
          UpdateSourceLocalMetadataContextTypes(config.second.sink);
        }
        if (local_metadata_context_types_.sink != config.second.source) {
          UpdateSinkLocalMetadataContextTypes(config.second.source);
        }
      }
    }
  }

  void StartSuspendTimeout(void) {
    StopSuspendTimeout();

    if (audioContextTypeManager_->IsInVoiceAssistant()) {
      log::debug("Voice Assistant is active, skip suspend timeout scheduling");
      return;
    }

    /* Group should tie in time to get requested status */
    uint64_t timeoutMs = kAudioSuspentKeepIsoAliveTimeoutMs;
    timeoutMs = bluetooth::os::GetSystemPropertyUint32(kAudioSuspentKeepIsoAliveTimeoutMsProp,
                                                       (uint32_t)timeoutMs);

    auto group = aseGroups_.FindById(active_group_id_);

    if (IsInVoipOrRegularCall() || (group != nullptr && !group->IsActiveConfirmed())) {
      /* Audio HAL might do additional Suspend/Resume calls - just keep CISes alive in case of call
       * and during the device switch use case.*/
      timeoutMs = kAudioSuspentKeepIsoAliveDuringCallTimeoutMs;
    }

    if (stack_config_get_interface()->get_pts_le_audio_disable_ases_before_stopping()) {
      timeoutMs += kAudioDisableTimeoutMs;
    }

    log::debug("Stream suspend_timeout_ started: {} ms", static_cast<int>(timeoutMs));

    alarm_set_on_mloop(
            suspend_timeout_, timeoutMs,
            [](void* data) {
              if (instance) {
                auto const group_id = PTR_TO_INT(data);
                log::debug("No resume request received. Stop the group ID: {}", group_id);
                instance->GroupStop(group_id);
              }
            },
            INT_TO_PTR(active_group_id_));
  }

  void StopSuspendTimeout(void) {
    if (alarm_is_scheduled(suspend_timeout_)) {
      log::debug("Cancel suspend timeout");
      alarm_cancel(suspend_timeout_);
    }
  }

  void AseInitialStateReadRequest(LeAudioDevice* leAudioDevice) {
    int ases_num = leAudioDevice->ases_.size();
    bool is_multiread_expected =
            gatt_profile_get_eatt_support_by_conn_id(leAudioDevice->conn_id_) && ases_num > 1 &&
            !btif_storage_is_gatt_multi_read_broken(leAudioDevice->address_);

    void* notify_flag_ptr = nullptr;

    tBTA_GATTC_MULTI multi_read{};

    for (int i = 0; i < ases_num; i++) {
      /* Last read ase characteristic should issue connected state callback to upper layer */
      if (leAudioDevice->notify_connected_after_read_ && (i == (ases_num - 1))) {
        notify_flag_ptr = INT_TO_PTR(leAudioDevice->notify_connected_after_read_);
      }

      if (true || !is_multiread_expected) {
        BtaGattQueue::ReadCharacteristic(leAudioDevice->conn_id_,
                                         leAudioDevice->ases_[i].hdls.val_hdl, OnGattReadRspStatic,
                                         notify_flag_ptr);
        continue;
      }

      multi_read.handles[i % GATT_MAX_READ_MULTI_HANDLES] = leAudioDevice->ases_[i].hdls.val_hdl;

      if ((i + 1) % GATT_MAX_READ_MULTI_HANDLES == 0) {
        multi_read.num_attr = GATT_MAX_READ_MULTI_HANDLES;
        BtaGattQueue::ReadMultiCharacteristic(leAudioDevice->conn_id_, multi_read,
                                              OnGattReadMultiRspStatic, notify_flag_ptr);
        memset(multi_read.handles, 0, GATT_MAX_READ_MULTI_HANDLES * sizeof(uint16_t));
      }
    }

    if (false && is_multiread_expected && (ases_num % GATT_MAX_READ_MULTI_HANDLES != 0)) {
      multi_read.num_attr = ases_num % GATT_MAX_READ_MULTI_HANDLES;
      BtaGattQueue::ReadMultiCharacteristic(leAudioDevice->conn_id_, multi_read,
                                            OnGattReadMultiRspStatic, notify_flag_ptr);
    }

    if (is_multiread_expected && com_android_bluetooth_flags_leaudio_gatt_multiread_quirk()) {
      if (alarm_is_scheduled(multi_read_quirk_timer_)) {
        return;
      }
      log::info("Fire quirk check for group {} for {} ms", leAudioDevice->group_id_,
                kAudioMultiReadQuirkTimeoutMs);
      alarm_set_on_mloop(
              multi_read_quirk_timer_, kAudioMultiReadQuirkTimeoutMs,
              [](void* data) {
                int group_id = PTR_TO_INT(data);
                if (instance) {
                  instance->HandleMultiReadQuirkTimer(group_id);
                }
              },
              INT_TO_PTR(leAudioDevice->group_id_));
    }
  }

  void OnGroupAddedCb(const RawAddress& address, const bluetooth::Uuid& uuid, int group_id) {
    log::info("address: {} group uuid {} group_id: {}", address, uuid, group_id);

    /* We are interested in the groups which are in the context of CAP */
    if (uuid != bluetooth::le_audio::uuid::kCapServiceUuid) {
      return;
    }

    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      return;
    }
    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      log::info("group already set: {}", leAudioDevice->group_id_);
      return;
    }

    group_add_node(group_id, address);
  }

  /* If device participates in streaming the group, it has to be stopped and
   * group needs to be reconfigured if needed to new configuration without
   * considering this removing device.
   */
  void SetDeviceAsRemovePendingAndStopGroup(LeAudioDevice* leAudioDevice) {
    log::info("device {}", leAudioDevice->address_);
    leAudioDevice->SetConnectionState(DeviceConnectState::REMOVING);
    leAudioDevice->closing_stream_for_disconnection_ = true;
    SetAudioSenderState(AudioState::READY_TO_RELEASE);
    GroupStop(leAudioDevice->group_id_);
  }

  void OnGroupMemberAddedCb(const RawAddress& address, int group_id) {
    log::info("address: {} group_id: {}", address, group_id);

    auto group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("Not interested in group id: {}", group_id);
      return;
    }

    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      return;
    }
    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      log::info("group already set: {}", leAudioDevice->group_id_);
      return;
    }

    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->AddStatisticForDevice(leAudioDevice,
                                                  LeAudioHealthDeviceStatType::VALID_CSIS);
    }

    group_add_node(group_id, address);
  }

  void OnGroupMemberRemovedCb(const RawAddress& address, int group_id) {
    log::info("address: {} group_id: {}", address, group_id);

    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      return;
    }
    if (leAudioDevice->group_id_ != group_id) {
      log::warn("Device: {} not assigned to the group.", leAudioDevice->address_);
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (group == nullptr) {
      log::info("device not in the group: {}, {}", leAudioDevice->address_, group_id);
      return;
    }

    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->RemoveStatistics(address, group->group_id_);
    }

    if (leAudioDevice->HaveActiveAse()) {
      SetDeviceAsRemovePendingAndStopGroup(leAudioDevice);
      return;
    }
    if (leAudioDevice->group_id_ == active_group_id_ && (group->Size() == 1)) {
      log::warn("Set device inactive before removing.");
      groupSetAndNotifyInactive(false);
    }
    group_remove_node(group, address);
  }

  void handleStateTimeoutWhenGoingToStreaming(LeAudioDeviceGroup* group) {
    log::info("group_id: {}", group->group_id_);

    group->SetTargetState(AseState::BTA_LE_AUDIO_ASE_STATE_IDLE);
    group->ClearAllCises();

    /* There is an issue with a setting up stream or any other operation which
     * are gatt operations. It means peer is not responsible. Lets close ACL
     */
    CancelStreamingRequest();
    LeAudioDevice* leAudioDevice = group->GetFirstActiveDevice();
    while (leAudioDevice) {
      DisconnectDevice(leAudioDevice, true, true);
      leAudioDevice->DeactivateAllAses();
      leAudioDevice = group->GetNextActiveDevice(leAudioDevice);
    }

    if (active_group_id_ == group->group_id_ && group->NumOfConnected() == 0) {
      log::info("All devices disconnected, group becomes inactive");
      groupSetAndNotifyInactive(/* autonomous_inactive */ false);
    }
  }

  void handleStateTimeoutWhenGoingToIdle(LeAudioDeviceGroup* group) {
    log::info("group_id: {}", group->group_id_);

    group->ClearAllCises();

    /* There is an issue with a closing stream. It might be during
     * reconfiguration, so make sure to cancel stream request if needed
     */
    if (group->IsPendingConfiguration() || group->IsSuspendedForReconfiguration()) {
      group->ClearPendingConfiguration();
      reconfigurationComplete();
    } else {
      CancelStreamingRequest();
    }

    /* Check if stream was closing for the purpose of Disconnecting the whole group
     */
    LeAudioDevice* leAudioDevice = group->GetFirstDevice();
    if (leAudioDevice == nullptr) {
      log::error("No devices. nothing to do");
      return;
    }

    bool disconnecting_device_by_user = false;
    for (auto tmpDevice = leAudioDevice; tmpDevice != nullptr;
         tmpDevice = group->GetNextDevice(tmpDevice)) {
      if (tmpDevice->closing_stream_for_disconnection_) {
        disconnecting_device_by_user = true;
        break;
      }
    }

    if (disconnecting_device_by_user) {
      /* Streaming were closing because user hit disconnect. Just disconnect all devices.*/
      while (leAudioDevice) {
        DisconnectDevice(leAudioDevice, true, false);
        leAudioDevice->DeactivateAllAses();
        leAudioDevice = group->GetNextDevice(leAudioDevice);
      }
    } else {
      /* Do recovery only for devices which had a problem with moving to IDLE state.
       * Those devices are marked as Active.
       */
      leAudioDevice = group->GetFirstActiveDevice();
      while (leAudioDevice) {
        DisconnectDevice(leAudioDevice, true, true);
        leAudioDevice->DeactivateAllAses();
        leAudioDevice = group->GetNextActiveDevice(leAudioDevice);
      }
    }

    if (active_group_id_ == group->group_id_ && group->NumOfConnected() == 0) {
      log::info("All devices disconnected, group becomes inactive");
      /* Group is disconnecting. Notify upper layer that group is inactive */
      groupSetAndNotifyInactive(/* autonomous_inactive */ false);
    }
  }

  /* This callback happens if kLeAudioDeviceSetStateTimeoutMs timeout happens
   * during transition from origin to target state
   */
  void OnLeAudioDeviceSetStateTimeout(int group_id) {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    if (!group) {
      /* Group removed */
      return;
    }

    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->AddStatisticForGroup(
              group, LeAudioHealthGroupStatType::STREAM_CREATE_SIGNALING_FAILED);
    }

    if (group->IsIsoParameterUpdateSupported() &&
        !ConfigIdManager::GetInstance()->IsActiveConfigReady(group)) {
      log::error("CIS update procedure doesn't finish for group {}", group_id);
    }

    if (group->IsInTransition()) {
      log::error(
              "State not achieved on time for group: group id {}, current state {}, target state: "
              "{}",
              group_id, ToString(group->GetState()), ToString(group->GetTargetState()));
    }

    group->PrintDebugState();

    if (group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_IDLE) {
      handleStateTimeoutWhenGoingToIdle(group);
    } else {
      handleStateTimeoutWhenGoingToStreaming(group);
    }
  }

  void UpdateLocationsAndContextsAvailability(LeAudioDeviceGroup* group,
                                              bool available_contexts_changed = false) {
    bool group_conf_changed = group->ReloadAudioLocations();
    group_conf_changed |= group->ReloadAudioDirections();

    log::verbose("group_id: {}, group_conf_changed: {} available_contexts_changed: {}",
                 group->group_id_, group_conf_changed, available_contexts_changed);
    if (group_conf_changed || available_contexts_changed) {
      if (!com_android_bluetooth_flags_leaudio_improve_configuration_caching()) {
        /* All the configurations should be recalculated for the new conditions */
        group->InvalidateCachedConfigurations();
        group->InvalidateGroupStrategy();
      }

      bool is_sink = group->audio_directions_ & bluetooth::le_audio::types::kLeAudioDirectionSink;
      bool is_source =
              group->audio_directions_ & bluetooth::le_audio::types::kLeAudioDirectionSource;
      callbacks_->OnAudioConf(group->audio_directions_, group->group_id_,
                              is_sink ? group->audio_locations_.sink : std::nullopt,
                              is_source ? group->audio_locations_.source : std::nullopt,
                              group->GetAvailableContexts().value());
      log::info("Sent out: {}", group->GetAvailableContexts().to_string());
    }
  }

  void SuspendedForReconfiguration() {
    if (audio_sender_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfSuspendForReconfig + "LocalSource",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      if (audio_receiver_state_ == AudioState::IDLE) {
        LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
        if (group &&
            (group->IsDirectionAvailableForConfiguration(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSource) ||
             group->HasCodecConfigurationForDirection(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSource))) {
          log::info("Suspended for SNK since current context has directional config");
          le_audio_sink_hal_client_->SuspendedForReconfiguration();
        }
      }

      if(le_audio_source_hal_client_) {
        le_audio_source_hal_client_->SuspendedForReconfiguration();
      }
    }
    if (audio_receiver_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfSuspendForReconfig + "LocalSink",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      if (audio_sender_state_ == AudioState::IDLE) {
        LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
        if (group &&
            (group->IsDirectionAvailableForConfiguration(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSink) ||
             group->HasCodecConfigurationForDirection(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSink))) {
          log::info("Suspended for SRC since current context has directional config");
          le_audio_source_hal_client_->SuspendedForReconfiguration();
        }
      }

      if(le_audio_sink_hal_client_) {
        le_audio_sink_hal_client_->SuspendedForReconfiguration();
      }
    }
    StartReconfigurationTimeout(active_group_id_);
  }

  void NotifyNonSuspendedReconfigInitiated() {
    if (CodecManager::GetInstance()->GetCodecLocation() !=
        bluetooth::le_audio::types::CodecLocation::ADSP) {
      return;
    }
    if (audio_sender_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              "IsoReconfigInitiatedLocalSource",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      le_audio_source_hal_client_->NotifyNonSuspendedReconfigInitiated();
    }
    if (audio_receiver_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              "IsoReconfigInitiatedLocalSink",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      le_audio_sink_hal_client_->NotifyNonSuspendedReconfigInitiated();
    }
  }

  void StreamSuspended(uint8_t remote_directions) {
    if (remote_directions & bluetooth::le_audio::types::kLeAudioDirectionSink) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfStreamSuspended + "LocalSource",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));

      le_audio_source_hal_client_->StreamSuspended();
    }
    if (remote_directions & bluetooth::le_audio::types::kLeAudioDirectionSource) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfStreamSuspended + "LocalSink",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));

      le_audio_sink_hal_client_->StreamSuspended();
    }
  }

  void ReconfigurationComplete(uint8_t remote_directions) {
    if (remote_directions & bluetooth::le_audio::types::kLeAudioDirectionSink) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfReconfigComplete + "LocalSource",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      if(le_audio_source_hal_client_) {
        le_audio_source_hal_client_->ReconfigurationComplete();
      }
    }
    if (remote_directions & bluetooth::le_audio::types::kLeAudioDirectionSource) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              kLogAfReconfigComplete + "LocalSink",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      if(le_audio_sink_hal_client_) {
        le_audio_sink_hal_client_->ReconfigurationComplete();
      }
    }

    auto group = aseGroups_.FindById(active_group_id_);
    if(group) {
      group->ClearSuspendedForReconfiguration();
    }
  }

  void CancelLocalAudioSourceStreamingRequest() {
    if(le_audio_source_hal_client_) {
      le_audio_source_hal_client_->CancelStreamingRequest();
    }

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfCancel + "LocalSource",
                                            "s_state: " + ToString(audio_sender_state_));

    SetAudioSenderState(AudioState::IDLE);
  }

  void CancelLocalAudioSinkStreamingRequest() {
    if(le_audio_sink_hal_client_) {
      le_audio_sink_hal_client_->CancelStreamingRequest();
    }

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfCancel + "LocalSink",
                                            "s_state: " + ToString(audio_receiver_state_));

    is_local_sink_metadata_available_ = false;
    SetAudioReceiverState(AudioState::IDLE);
  }

  void CancelLocalAudioSourceStreamingRequestWithUnsupported() {
    if(le_audio_source_hal_client_) {
      le_audio_source_hal_client_->CancelStreamingRequestWithUnsupported();
    }

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfCancel + "LocalSource",
                                            "s_state: " + ToString(audio_sender_state_));

    SetAudioSenderState(AudioState::IDLE);
  }

  void CancelLocalAudioSinkStreamingRequestWithUnsupported() {
    if(le_audio_sink_hal_client_) {
      le_audio_sink_hal_client_->CancelStreamingRequestWithUnsupported();
    }

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfCancel + "LocalSink",
                                            "s_state: " + ToString(audio_receiver_state_));

    is_local_sink_metadata_available_ = false;
    SetAudioReceiverState(AudioState::IDLE);
  }

  void CancelStreamingRequest() {
    log::info(" audio_sender_state {}, audio_receiver_state {}",
              bluetooth::common::ToString(audio_sender_state_),
              bluetooth::common::ToString(audio_receiver_state_));

    if (audio_sender_state_ >= AudioState::READY_TO_START) {
      CancelLocalAudioSourceStreamingRequest();
    }

    if (audio_receiver_state_ >= AudioState::READY_TO_START) {
      CancelLocalAudioSinkStreamingRequest();
    }
  }

  void group_add_node(const int group_id, const RawAddress& address,
                      bool update_group_module = false) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    LeAudioDeviceGroup* new_group;
    LeAudioDeviceGroup* old_group = nullptr;

    if (!leAudioDevice) {
      /* TODO This part possible to remove as this is to handle adding device to
       * the group which is unknown and not connected.
       */
      log::info("leAudioDevice unknown , address: {} group: 0x{:x}", address, group_id);

      if (group_id == bluetooth::groups::kGroupUnknown) {
        return;
      }

      log::info("Set member adding ...");
      leAudioDevices_.Add(address, DeviceConnectState::CONNECTING_BY_USER);
      leAudioDevice = leAudioDevices_.FindByAddress(address);
    } else {
      if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
        old_group = aseGroups_.FindById(leAudioDevice->group_id_);
      }
    }

    auto id = DeviceGroups::Get()->GetGroupId(address, bluetooth::le_audio::uuid::kCapServiceUuid);
    if (group_id == bluetooth::groups::kGroupUnknown) {
      if (id == bluetooth::groups::kGroupUnknown) {
        DeviceGroups::Get()->AddDevice(address, bluetooth::le_audio::uuid::kCapServiceUuid);
        /* We will get back here when group will be created */
        return;
      }

      new_group = aseGroups_.Add(id);
      if (!new_group) {
        log::error("can't create group - group is already there?");
        return;
      }
    } else {
      log::assert_that(id == group_id, "group id missmatch? leaudio id: {}, groups module {}",
                       group_id, id);
      new_group = aseGroups_.FindById(group_id);
      if (!new_group) {
        new_group = aseGroups_.Add(group_id);
      } else {
        if (new_group->IsDeviceInTheGroup(leAudioDevice)) {
          return;
        }
      }
    }

    log::debug("New group {}, id: {}", std::format_ptr(new_group), new_group->group_id_);

    /* If device was in the group and it was not removed by the application,
     * lets do it now
     */
    if (old_group) {
      group_remove_node(old_group, address, update_group_module);
    }

    new_group->AddNode(leAudioDevices_.GetByAddress(address));

    bool group_has_broken_node = false;
    auto* dev = new_group->GetFirstDevice();
    while (dev) {
      if (dev->address_ != address && btif_storage_is_gatt_multi_read_broken(dev->address_)) {
        group_has_broken_node = true;
        break;
      }
      dev = new_group->GetNextDevice(dev);
    }

    if (group_has_broken_node) {
      log::info("Group-level inheritance: flagging newly added node {} as multi-read broken",
                address);
      btif_storage_set_gatt_multi_read_broken(address);
    }

    if (group_id != bluetooth::groups::kGroupUnknown && group_id == active_group_id_) {
      new_group->StartConnSubrateIfNeeded();
    }

    callbacks_->OnGroupNodeStatus(address, new_group->group_id_, GroupNodeStatus::ADDED);

    /* If device is connected and added to the group, lets read ASE states */
    if (leAudioDevice->conn_id_ != GATT_INVALID_CONN_ID) {
      AseInitialStateReadRequest(leAudioDevice);
    }

    if (leAudioDevice->GetConnectionState() == DeviceConnectState::CONNECTED) {
      UpdateLocationsAndContextsAvailability(new_group);
    }
  }

  void GroupAddNode(const int group_id, const RawAddress& address) override {
    auto id = DeviceGroups::Get()->GetGroupId(address, bluetooth::le_audio::uuid::kCapServiceUuid);
    if (id == group_id) {
      return;
    }

    if (id != bluetooth::groups::kGroupUnknown) {
      DeviceGroups::Get()->RemoveDevice(address, id);
    }

    DeviceGroups::Get()->AddDevice(address, bluetooth::le_audio::uuid::kCapServiceUuid, group_id);
  }

  void remove_group_if_possible(LeAudioDeviceGroup* group) {
    if (!group) {
      log::verbose("group is null");
      return;
    }
    log::verbose("Group {}, id: {}, size: {}, is cig_state {}", std::format_ptr(group),
                 group->group_id_, group->Size(), ToString(group->cig.GetState()));
    if (group->IsEmpty() && (group->cig.GetState() == bluetooth::le_audio::types::CigState::NONE)) {
      lastNotifiedGroupStreamStatusMap_.erase(group->group_id_);
      aseGroups_.Remove(group->group_id_);
    }
  }

  void group_remove_node(LeAudioDeviceGroup* group, const RawAddress& address,
                         bool update_group_module = false) {
    int group_id = group->group_id_;
    auto leAudioDevice = leAudioDevices_.GetByAddress(address);

    if (leAudioDevice) {
      if (group_id == active_group_id_) {
        leAudioDevice->StopConnSubrate();
      }

      group->RemoveNode(leAudioDevice);
    }

    if (update_group_module) {
      int groups_group_id =
              DeviceGroups::Get()->GetGroupId(address, bluetooth::le_audio::uuid::kCapServiceUuid);
      if (groups_group_id == group_id) {
        DeviceGroups::Get()->RemoveDevice(address, group_id);
      }
    }

    callbacks_->OnGroupNodeStatus(address, group_id, GroupNodeStatus::REMOVED);

    /* Remove group if this was the last leAudioDevice in this group */
    if (group->IsEmpty()) {
      remove_group_if_possible(group);
      return;
    }
    /* Reset preferred config when last leAudioDevice remove*/
    group->ResetPreferredAudioSetConfiguration();
    /* Removing node from group requires updating group context availability */
    UpdateLocationsAndContextsAvailability(group);
  }

  void GroupRemoveNode(const int group_id, const RawAddress& address) override {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    log::info("group_id: {} address: {}", group_id, address);

    if (!leAudioDevice) {
      log::error("Skipping unknown leAudioDevice, address: {}", address);
      return;
    }

    if (leAudioDevice->group_id_ != group_id) {
      log::error("Device is not in group_id: {}, but in group_id: {}", group_id,
                 leAudioDevice->group_id_);
      return;
    }

    if (group == nullptr) {
      log::error("device not in the group ?!");
      return;
    }

    if (leAudioDevice->HaveActiveAse()) {
      SetDeviceAsRemovePendingAndStopGroup(leAudioDevice);
      return;
    }

    group_remove_node(group, address, true);
  }

  /* Return true if stream is started */
  bool GroupStream(LeAudioDeviceGroup* group, LeAudioContextType configuration_context_type,
                   const BidirectionalPair<AudioContexts>& remote_contexts) {
    log::assert_that(group != nullptr, "Group shall not be null");

    log::verbose(
            "configuration_context_type= {}, remote sink contexts= {}, remote source contexts= {}",
            ToString(configuration_context_type), ToString(remote_contexts.sink),
            ToString(remote_contexts.source));

    if (configuration_context_type >= LeAudioContextType::RFU) {
      log::error("stream context type is not supported: {}",
                 ToHexString(configuration_context_type));
      return false;
    }

    log::info("group state={}, target_state={}", ToString(group->GetState()),
              ToString(group->GetTargetState()));

    if (!group->IsAnyDeviceConnected()) {
      log::error("group {} is not connected", group->group_id_);
      return false;
    }

    /* Check if any group is in the transition state. If so, we don't allow to
     * start new group to stream
     */
    if (group->IsInTransition()) {
      /* WARNING: Due to group state machine limitations, we should not
       * interrupt any ongoing transition. We will check if another
       * reconfiguration is needed once the group reaches streaming state.
       */
      log::warn(
              "Group is already in the transition state. Waiting for the target "
              "state to be reached.");
      return false;
    }

    /* Do not put the TBS CCID when not using Telecom for the VoIP calls. */
    auto ccid_contexts = remote_contexts;
    if (IsInVoipCall() && !IsInCall()) {
      ccid_contexts.sink.unset(LeAudioContextType::CONVERSATIONAL);
      ccid_contexts.source.unset(LeAudioContextType::CONVERSATIONAL);
    }

    bool group_is_streaming = group->IsStreaming();

    BidirectionalPair<std::vector<uint8_t>> ccids = {
            .sink = ContentControlIdKeeper::GetInstance()->GetAllCcids(ccid_contexts.sink),
            .source = ContentControlIdKeeper::GetInstance()->GetAllCcids(ccid_contexts.source)};
    if (group->IsPendingConfiguration() || group->IsAbrPending()) {
      return groupStateMachine_->ConfigureStream(group, configuration_context_type_,
                                                 remote_contexts, ccids);
    } else if (!group_is_streaming) {
      speed_start_setup(group->group_id_, configuration_context_type, group->NumOfConnected());
    }

    bool result = groupStateMachine_->StartStream(group, configuration_context_type,
                                                  remote_contexts, ccids);
    setConfigurationContextType(configuration_context_type);
    log::debug("result: {}", result);

    if (result && !group_is_streaming) {
      /* Notify Java about new configuration when start stream has been accepted and
       * it is not metadata update
       */
      SendAudioGroupCurrentCodecConfigChanged(group);
    }

    return result;
  }

  void GroupStream(const int group_id, uint16_t context_type) override {
    BidirectionalPair<AudioContexts> initial_contexts = {AudioContexts(context_type),
                                                         AudioContexts(context_type)};
    auto group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("unknown group id: {}", group_id);
      return;
    }

    GroupStream(group, LeAudioContextType(context_type), initial_contexts);
  }

  void GroupSuspend(const int group_id) override {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    if (!group) {
      log::error("unknown group id: {}", group_id);
      return;
    }

    if (!group->IsAnyDeviceConnected()) {
      log::error("group is not connected");
      return;
    }

    if (group->IsInTransition()) {
      log::info(", group is in transition from: {} to: {}", ToString(group->GetState()),
                ToString(group->GetTargetState()));
      return;
    }

    if (group->GetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      log::error(", invalid current state of group: {}", ToString(group->GetState()));
      return;
    }

    groupStateMachine_->SuspendStream(group);
  }

  void CheckAndNotifyGroupActive(const int group_id) {
    log::info("group id: {}", group_id);
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("unknown group id: {}", group_id);
      return;
    }

    /* Reset sink and source listener notified status */
    sink_monitor_notified_status_ = std::nullopt;
    source_monitor_notified_status_ = std::nullopt;

    SendAudioGroupSelectableCodecConfigChanged(group);
    SendAudioGroupCurrentCodecConfigChanged(group);
    group->StartConnSubrateIfNeeded();

    if (com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization() &&
        audioContextTypeManager_->IsInVoiceAssistant()) {
      auto* vap_server = bluetooth::vap::GetVapServer();
      if (vap_server) {
        log::info("Group active while in Voice Assistant: NotifyVaSessionStarted");
        vap_server->NotifyVaSessionStarted(GetGroupDevices(active_group_id_), true);
      }
    }

    callbacks_->OnGroupStatus(active_group_id_, GroupStatus::ACTIVE);

    /* Notify metadata update for dual mode audio profile selection */
#ifdef __ANDROID__
    if (bluetooth::os::GetSystemPropertyBool(
                  kIsDualModeAudioEnabledProperty, false)) {
      uint16_t context_update_ = LeAudioContextToIntContent(configuration_context_type_);
      log::info("OnMetadataUpdate for context type: {} when device became active",
                    ToHexString(configuration_context_type_));
      callbacks_->OnMetadataUpdate(context_update_);
    }
#endif
  }

  void CheckAndNotifyGroupInactive(const int group_id) {
    log::info(
            "defer_notify_inactive_until_stop_: {}, defer_notify_active_until_stop_: {}, group_id: "
            "{}",
            defer_notify_inactive_until_stop_, defer_notify_active_until_stop_, group_id);
    if (defer_notify_inactive_until_stop_) {
      if (!defer_notify_active_until_stop_) {
        active_group_id_ = bluetooth::groups::kGroupUnknown;
        StopAudio();
        ClientAudioInterfaceRelease();
      }
      //Check below when device switch happens during call and enhance if required.
      if (IsInCall()) {
        log::debug("Clear cached call updates during group In-Active");
        track_in_call_update_ = 0;
        defer_call_reconfig_ = false;
        defer_reconfig_complete_update_ = false;
        auto group = aseGroups_.FindById(group_id);
        if (group) {
          group->ClearStreamingPendingTargetState();
        }
      } else {
        log::debug("Clear cached call end updates during group In-Active");
        defer_media_reconfig_ = false;
      }
      callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
    }
  }

  void GroupStop(const int group_id) override {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    if (!group) {
      log::error("unknown group id: {}", group_id);
      return;
    }

    if (group->IsEmpty()) {
      log::error("group is empty");
      return;
    }

    groupStateMachine_->StopStream(group);
    if (group->IsReleasing()) {
      if (audio_sender_state_ != AudioState::IDLE) {
        SetAudioSenderState(AudioState::RELEASING);
      }

      if (audio_receiver_state_ != AudioState::IDLE) {
        SetAudioReceiverState(AudioState::RELEASING);
      }
    }
  }

  void GroupDestroy(const int group_id) override {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    if (!group) {
      log::error("unknown group id: {}", group_id);
      return;
    }

    // Disconnect and remove each device within the group
    auto* dev = group->GetFirstDevice();
    while (dev) {
      auto* next_dev = group->GetNextDevice(dev);
      RemoveDevice(dev->address_);
      dev = next_dev;
    }
  }

  void UpdateCodecConfigPreferenceToHal(
          const bluetooth::le_audio::btle_audio_codec_config_t* input_codec_config,
          const bluetooth::le_audio::btle_audio_codec_config_t* output_codec_config) {
    if (le_audio_sink_hal_client_ && input_codec_config) {
      log::info("input codec type: {}, input codec priority: {}",
                   input_codec_config->codec_type, input_codec_config->codec_priority);
      le_audio_sink_hal_client_->SetCodecPriority(
              bluetooth::le_audio::utils::translateCodecIdToLeAudioCodecId(
                      input_codec_config->codec_id),
              input_codec_config->codec_priority);
    }
    if (le_audio_source_hal_client_ && output_codec_config) {
      log::info("output codec type: {}, output codec priority: {}",
                   output_codec_config->codec_type, output_codec_config->codec_priority);
      le_audio_source_hal_client_->SetCodecPriority(
              bluetooth::le_audio::utils::translateCodecIdToLeAudioCodecId(
                      output_codec_config->codec_id),
              output_codec_config->codec_priority);
    }
  }

  void SetCodecConfigPreference(
          int group_id, bluetooth::le_audio::btle_audio_codec_config_t input_codec_config,
          bluetooth::le_audio::btle_audio_codec_config_t output_codec_config) override {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    if (!group) {
      log::error("Unknown group id: %d", group_id);
      return;
    }

    bool lex_enablement_changed = false;
    bool lex_enabled = group->IsLeXCodecEnabled();

    if (!CodecManager::GetInstance()->IsUsingCodecExtensibility()) {
      if (output_codec_config.codec_type ==
          bluetooth::le_audio::btle_audio_codec_index_t::LE_AUDIO_CODEC_INDEX_SOURCE_APTX_LEX) {
        group->DisableLeXCodec(false);
        lex_enablement_changed = lex_enabled != group->IsLeXCodecEnabled() && group->IsLeXDevice();
        log::debug("Enabling LeX Codec, enablement_changed={}", lex_enablement_changed);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::MEDIA);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::SOUNDEFFECTS);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::NOTIFICATIONS);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::CONVERSATIONAL);
      } else if (output_codec_config.codec_type ==
          bluetooth::le_audio::btle_audio_codec_index_t::LE_AUDIO_CODEC_INDEX_SOURCE_DEFAULT) {
        group->DisableLeXCodec(true);
        lex_enablement_changed = lex_enabled != group->IsLeXCodecEnabled() && group->IsLeXDevice();
        log::debug("Disabling LeX Codec, enablement_changed={}", lex_enablement_changed);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::MEDIA);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::SOUNDEFFECTS);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::NOTIFICATIONS);
        group->UpdateAudioSetConfigurationCache(LeAudioContextType::CONVERSATIONAL);
      }
    }

    log::debug("Group id: {} active_group_id_: {}", group_id, active_group_id_);
    if (group_id != active_group_id_) {
      log::warn("Selected group is not active.");
      return;
    }

    log::info("output codec type: {}, input codec type: {}",
                    output_codec_config.codec_type, input_codec_config.codec_type);
    UpdateCodecConfigPreferenceToHal(&input_codec_config, &output_codec_config);
    if (group->SetPreferredAudioSetConfiguration(input_codec_config, output_codec_config)) {
      log::info("group id: {}, setting preferred codec is successful.", group_id);
    } else {
      log::warn("group id: {}, setting preferred codec is failed.", group_id);
      if (!lex_enablement_changed)
        return;
    }

    if (SetConfigurationAndStopStreamWhenNeeded(group, configuration_context_type_)) {
      log::debug("Group id {} do the reconfiguration based on preferred codec config", group_id);
    } else {
      if (group->GetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
        log::debug("Group id {} not streaming, update codec config for media as default", group_id);
        SendAudioGroupContextCodecConfigChanged(group, LeAudioContextType::MEDIA);
      } else {
        log::debug("Group id {} is streaming, but reconfiguration not needed", group_id);
      }
    }
  }

  void SetCcidInformation(int ccid, int context_type) override {
    log::debug("Ccid: {}, context type {}", ccid, context_type);

    ContentControlIdKeeper::GetInstance()->SetCcid(AudioContexts(context_type), ccid);
  }

  void ProcessCallAvailbilityToUpdateMetadata(bool in_cs_or_voip_call) {
    log::debug("in_cs_or_voip_call: {}", in_cs_or_voip_call);
    if (in_cs_or_voip_call == true) {
      log::info(
              "active group_id: {}, IN: audio_receiver_state_: {}, "
              "audio_sender_state_: {}",
              active_group_id_, ToString(audio_receiver_state_), ToString(audio_sender_state_));

      auto group = aseGroups_.FindById(active_group_id_);
      if (!group) {
        log::error("Invalid group: {}", static_cast<int>(active_group_id_));
        return;
      }

      if (((audio_sender_state_ == AudioState::IDLE) &&
           (audio_receiver_state_ == AudioState::IDLE)) ||
          (audio_sender_state_ > AudioState::IDLE)) {
        ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
      } else if (audio_receiver_state_ > AudioState::IDLE) {
        ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSource);
      }
    }
  }

  void initReconfiguration(
          LeAudioDeviceGroup* group, LeAudioContextType previous_context_type,
          LeAudioContextType target_context_type = LeAudioContextType::UNSPECIFIED) {
    log::debug(" group_id: {}, previous context_type {}, target context_type {}", group->group_id_,
               ToString(previous_context_type), ToString(target_context_type));
    pre_configuration_context_type_ = previous_context_type;
    group->SetPendingConfiguration();

    /* Race guard: if the group is already releasing towards IDLE (e.g. the audio
     * suspend-timeout fired a GroupStop just before this reconfiguration was
     * requested), StopStream() below early-returns in IsReleasingOrIdle() and no
     * fresh RELEASING status callback is raised. In that case the RELEASING
     * handler already ran with pending_configuration unset and therefore skipped
     * SuspendedForReconfiguration(). Drive it here so the Audio HAL is suspended
     * for reconfiguration (ack CTRL_ACK_RECONFIGURATION) and the pending
     * configuration can complete, instead of leaving audio_sender_state_ /
     * audio_receiver_state_ stuck in RELEASING. */
    if (group->IsReleasingOrIdle() &&
        (audio_sender_state_ != AudioState::IDLE ||
         audio_receiver_state_ != AudioState::IDLE) &&
        !group->IsSuspendedForReconfiguration()) {
      log::warn(
              "group {} already releasing/idle; driving SuspendedForReconfiguration "
              "for the late pending configuration",
              group->group_id_);
      SuspendedForReconfiguration();
      group->SetSuspendedForReconfiguration();
    }

    bool teardown_required = IsoUpdatePolicy::IsTeardownCisRequired(*group);
    log::debug(" group_id: {}, previous context_type {}, IsTeardownCisRequired={}",
               group->group_id_, ToString(previous_context_type), teardown_required);
    if (group->IsIsoParameterUpdateSupported() && !teardown_required) {
      group->SetTargetUpdatePacketSequenceNumber(kUpdatePacketSequenceNumberUninitialized);
      groupStateMachine_->SuspendStream(group);
    } else {
      groupStateMachine_->StopStream(group);
    }

    auto speed_context = target_context_type;
    if (speed_context == LeAudioContextType::UNSPECIFIED) {
      speed_context = configuration_context_type_;
    }

    speed_start_setup(group->group_id_, speed_context, group->NumOfConnected(), true);
  }

  void SetInCall(bool in_call) override {
    log::debug("in_call: {}", in_call);
    if (!in_call) {
      track_in_call_update_ = 0;
      defer_call_reconfig_ = false;
      defer_reconfig_complete_update_ = false;
    } else {
      defer_media_reconfig_ = false;
    }

    if (in_call == in_call_) {
      log::verbose("no state change {}", in_call);
      return;
    }

    in_call_ = in_call;
    audioContextTypeManager_->SetInCall(in_call);

    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      log::debug("There is no active group");
      return;
    }

    if (defer_notify_inactive_until_stop_) {
      log::debug("Device is pending for inactive until stop.");
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (group && !in_call) {
      group->ClearStreamingPendingTargetState();
    }

    //If group is under configuring/streaming to other context, it should do reconfiguration.
    if (!group || (!group->IsStreaming() &&
                    group->GetTargetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING &&
                    !(group->IsSuspendedForReconfiguration() &&
                             configuration_context_type_ != LeAudioContextType::CONVERSATIONAL))) {
      log::debug("{} is not streaming or not configuring to other contexts", active_group_id_);
      if (!in_call) {
        log::info("Clear decoding and encoding session metadata while call ended");
        std::vector<record_track_metadata_v7> empty_tracks = {};
        audioContextTypeManager_->SetDecodingSessionMetadata(empty_tracks);
        /* Also clear encoding metadata so updateVoipState() resets in_voip_ after a
         * rejected call (RINGING->DISCONNECTED before streaming began). Without this,
         * CONVERSATIONAL set during RINGING persists and causes the next MIC session to
         * select CONVERSATIONAL context instead of LIVE. Safe to clear unconditionally:
         * this branch is only reached when the group is not streaming and not targeting
         * streaming, so no active Audio HAL source session exists that could have set
         * valid non-call encoding metadata. */
        std::vector<struct playback_track_metadata_v7> empty_enc_tracks = {};
        audioContextTypeManager_->SetEncodingSessionMetadata(empty_enc_tracks);
      }
      if (group && group->IsSuspendedForReconfiguration()) {
        log::error("AHAL is still in suspend state, send resume.");
        reconfigurationComplete();
      }
      return;
    }

    bool reconfigure = false;

    if (in_call_) {
      log::info("configuration_context_type_: {}", ToString(configuration_context_type_));
      log::debug("local_metadata_context_types_ sink: {}  source: {}",
                 local_metadata_context_types_.sink.to_string(),
                 local_metadata_context_types_.source.to_string());
      //Below check is to handle the use-cases like Media->Live->Call
      if (local_metadata_context_types_.source != local_metadata_context_types_.sink) {
        log::info("Different local_metadata_context_types_ on source and sink, clear sink");
        local_metadata_context_types_.sink.clear();
      }

      if (group->IsDirectionAvailableForConfiguration(
          configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSink)) {
        in_call_metadata_context_types_.source = local_metadata_context_types_.source;
        /* Do not cache transient RINGTONE as the pre-call restore context. When a ringtone
         * plays during RINGING, local_metadata may hold RINGTONE. If a subsequent
         * SetInCall(true) snapshots it, SetInCall(false) teardown would restore RINGTONE,
         * keeping in_voip_=true after the call ends. Strip it at save time so the cache
         * always holds a valid post-call resumable context (MEDIA, LIVE, GAME, etc.). */
        in_call_metadata_context_types_.source.unset(LeAudioContextType::RINGTONE);
      }
      if (group->IsDirectionAvailableForConfiguration(
          configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSource)) {
        in_call_metadata_context_types_.sink = local_metadata_context_types_.sink;
      }

      log::debug("in_call_metadata_context_types_ sink: {}  source: {}",
                 in_call_metadata_context_types_.sink.to_string(),
                 in_call_metadata_context_types_.source.to_string());

      auto audio_set_conf = group->GetConfiguration(LeAudioContextType::CONVERSATIONAL);
      if (audio_set_conf && group->IsGroupConfiguredTo(*audio_set_conf)) {
        if (group->IsPendingConfiguration() &&
                configuration_context_type_ != LeAudioContextType::CONVERSATIONAL) {
          log::info("stack is pending configuration, defer call reconfig.");
          defer_call_reconfig_ = true;
        }
        if (configuration_context_type_ == LeAudioContextType::VOICEASSISTANTS) {
          // does NOT return — allows reconfiguration to proceed
          log::info("Call is coming, do reconfiguration for a call");
        } else {
          // already in CONVERSATIONAL or other stable state, no reconfig needed
          log::info("Call is coming, but CIG already set for a call");
          return;
        }
      }
      log::info("Call is coming, speed up reconfiguration for a call");
      /* If dual mode is enabled and duplex preference is not LE audio,
       * no need to reconfigure LE audio stream for a call. HFP will handle it.
       * This prevents CIG creation for CONVERSATIONAL when LE audio is not streaming*/
      if (IsPreferredProfileLeAudioInDualMode(group)) {
        log::info(
                "Dual mode enabled and duplex preference is not LE audio, "
                "skip reconfiguration to CONVERSATIONAL for group {}",
                group->group_id_);
        return;
      }
      local_metadata_context_types_.sink.clear();
      local_metadata_context_types_.source.clear();
      reconfigure = true;
    } else {
      if (configuration_context_type_ == LeAudioContextType::CONVERSATIONAL) {
        log::info("Call is ended, speed up reconfiguration for media");
        if (group->GetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING &&
            group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
          if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
              LeAudioBroadcaster::Get()->IsLeAudioBroadcastActive() &&
              ((in_call_metadata_context_types_.sink.none() &&
               in_call_metadata_context_types_.source.none()) ||
               in_call_metadata_context_types_.source.test(LeAudioContextType::MEDIA))) {
            log::info("Broadcast is active, skip defer and proceed with SetInCall handling");
          } else {
            log::info("stack is pending for CONVERSATIONAL streaming, defer media reconfiguration");
            defer_media_reconfig_ = true;
            return;
          }
        }
        auto other_sources = in_call_metadata_context_types_.source;
        other_sources.unset_all(LeAudioContextType::SOUNDEFFECTS |
                                LeAudioContextType::NOTIFICATIONS);
        if (other_sources.none() && in_call_metadata_context_types_.sink.none()) {
          log::debug(
                  "No metadata or only sfx & notifications metadata, let's add Media which will "
                  "force reconfiguration");
          in_call_metadata_context_types_.source.set(LeAudioContextType::MEDIA);
        }
        local_metadata_context_types_ = in_call_metadata_context_types_;
        log::debug("restored local_metadata_context_types_ sink: {}  source: {}",
                   local_metadata_context_types_.sink.to_string(),
                   local_metadata_context_types_.source.to_string());
        in_call_metadata_context_types_.sink.clear();
        in_call_metadata_context_types_.source.clear();
        /* Remove RINGTONE from the restored post-call context before calling
         * OverrideContextTypes. RINGTONE in in_call_metadata indicates a stale
         * ringtone backup caused by a concurrent SetInCall(true) overwriting the
         * original pre-call MEDIA/LIVE snapshot. Leaving it causes updateVoipState()
         * to keep in_voip_=true, which makes a subsequent MIC recording session
         * select CONVERSATIONAL instead of LIVE. */
        local_metadata_context_types_.source.unset(LeAudioContextType::RINGTONE);
        if (local_metadata_context_types_.sink.none() &&
            local_metadata_context_types_.source.none()) {
          local_metadata_context_types_.source.set(LeAudioContextType::MEDIA);
        }
        // Force reconfig
        audioContextTypeManager_->OverrideContextTypes(local_metadata_context_types_);
        reconfigure = true;
      }
    }

    log::debug("reconfigure: {} ", reconfigure);
    if (reconfigure) {
      if (in_call_) {
        track_in_call_update_ |= IN_CALL_TRUE_UPDATE_FROM_BT_APP;
        log::debug("set track_in_call_update_: {} ", track_in_call_update_);
        if (((audio_sender_state_ == AudioState::IDLE) &&
             (audio_receiver_state_ == AudioState::IDLE)) ||
            (audio_sender_state_ > AudioState::IDLE)) {
          ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
        } else if (audio_receiver_state_ > AudioState::IDLE) {
          ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSource);
        }
      } else {
        ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
      }
    }
  }

  void SetAllowlistFlag(const RawAddress& address, bool allowed) override {
    log::info("{}: {}", address, allowed ? "allowed" : "not allowed");
    auto leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (leAudioDevice == nullptr) {
      log::warn("{} is null", address);
      return;
    }

    leAudioDevice->allowlist_flag_ = allowed;
  }

  bool IsInCall() override {
    log::debug("in_call_: {}", in_call_);
    return audioContextTypeManager_->IsInCall();
  }

  void SetInVoipCall(bool in_call) override {
    log::debug("in_voip_call: {}", in_call);
    in_voip_call_ = in_call;

    if (!in_voip_call_) {
      if (configuration_context_type_ == LeAudioContextType::CONVERSATIONAL) {
        log::info("Voip call is ended, clear sink context type");
        local_metadata_context_types_.sink.clear();
        /* Strip RINGTONE from source before OverrideContextTypes: when the VoIP call
         * setup involved ringtone playback, local_metadata.source can still hold RINGTONE
         * at teardown. Passing it to OverrideContextTypes causes updateVoipState() to keep
         * in_voip_=true, breaking subsequent MIC recording context selection. */
        local_metadata_context_types_.source.unset(LeAudioContextType::RINGTONE);
        audioContextTypeManager_->OverrideContextTypes(local_metadata_context_types_);
      }
    }
  }

  bool IsInVoipCall() override {
    log::debug("in_voip_call_: {}", in_voip_call_);
    return audioContextTypeManager_->IsInVoip();
  }

  bool IsInIdle() override {
    log::info("audio_sender_state_: {}, audio_receiver_state_: {}", audio_sender_state_,
              audio_receiver_state_);
    return audio_sender_state_ == AudioState::IDLE && audio_receiver_state_ == AudioState::IDLE;
  }

  bool IsInVoipOrRegularCall() { return IsInCall() || IsInVoipCall(); }

  bool IsInStreaming() override {
    log::info("audio_sender_state_: {}, audio_receiver_state_: {}", audio_sender_state_,
              audio_receiver_state_);
    return audio_sender_state_ == AudioState::STARTED ||
           audio_receiver_state_ == AudioState::STARTED;
  }
  void SetUnicastMonitorMode(uint8_t local_directions, bool enable) override {
    if ((local_directions & bluetooth::le_audio::types::kLeAudioDirectionBoth) == 0) {
      log::error("invalid direction: 0x{:02x} monitor mode set", local_directions);
      return;
    }

    if (local_directions & bluetooth::le_audio::types::kLeAudioDirectionSink) {
      log::debug("enable: {}", enable);
      sink_monitor_mode_ = enable;
    }

    if (local_directions & bluetooth::le_audio::types::kLeAudioDirectionSource) {
      log::debug("enable: {}", enable);
      source_monitor_mode_ = enable;
    }

    if (!enable) {
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (!group || !group->IsStreaming()) {
      notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
      notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
      return;
    }

    switch (audio_receiver_state_) {
      case AudioState::IDLE:
        notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
        break;
      case AudioState::STARTED:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
      case AudioState::RELEASING:
      case AudioState::READY_TO_RELEASE:
        notifyAudioLocalSink(UnicastMonitorModeStatus::STREAMING);
        break;
      case AudioState::READY_TO_START:
        notifyAudioLocalSink(UnicastMonitorModeStatus::STREAMING_REQUESTED);
        break;
    }

    switch (audio_sender_state_) {
      case AudioState::IDLE:
        notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
        break;
      case AudioState::STARTED:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
      case AudioState::RELEASING:
      case AudioState::READY_TO_RELEASE:
        notifyAudioLocalSource(UnicastMonitorModeStatus::STREAMING);
        break;
      case AudioState::READY_TO_START:
        notifyAudioLocalSource(UnicastMonitorModeStatus::STREAMING_REQUESTED);
        break;
    }
  }

  void SendAudioProfilePreferences(const int group_id, bool is_output_preference_le_audio,
                                   bool is_duplex_preference_le_audio) override {
    log::info("group_id: {}, is_output_preference_le_audio: {}, is_duplex_preference_le_audio: {}",
              group_id, is_output_preference_le_audio, is_duplex_preference_le_audio);
    if (group_id == bluetooth::groups::kGroupUnknown) {
      log::warn("Unknown group_id");
      return;
    }
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::warn("group_id {} does not exist", group_id);
      return;
    }

    group->is_output_preference_le_audio = is_output_preference_le_audio;
    group->is_duplex_preference_le_audio = is_duplex_preference_le_audio;
  }

  void ReStartAudioSession(LeAudioDeviceGroup* group, LeAudioCodecConfiguration* source_config,
                           LeAudioCodecConfiguration* sink_config) {
    /* Restart audio session when bluetooth frame duration
     * is different from audio framework to avoid audio choppy
     * this is called when we bluetooth frame duration is changed
     */
    log::verbose("");
    log::assert_that(active_group_id_ != bluetooth::groups::kGroupUnknown,
                     "Active group is not set.");
    log::assert_that(le_audio_source_hal_client_ != nullptr, "Source session not acquired");
    log::assert_that(le_audio_sink_hal_client_ != nullptr, "Sink session not acquired");

    /* We assume that peer device always use same frame duration */
    uint32_t frame_duration_us = 0;
    if (!source_config->IsInvalid()) {
      frame_duration_us = source_config->data_interval_us;
    } else if (!sink_config->IsInvalid()) {
      frame_duration_us = sink_config->data_interval_us;
    } else {
      log::assert_that(true, "Both configs are invalid");
    }

    if (alarm_is_scheduled(suspend_timeout_)) {
      alarm_cancel(suspend_timeout_);
    }

    StopAudio();

    le_audio_source_hal_client_->Stop();
    le_audio_sink_hal_client_->Stop();

    audio_framework_source_config.data_interval_us = frame_duration_us;
    le_audio_source_hal_client_->Start(audio_framework_source_config, audioSinkReceiver);

    /* We use same frame duration for sink/source */
    audio_framework_sink_config.data_interval_us = frame_duration_us;

    /* If group supports more than 16kHz for the microphone in converstional
     * case let's use that also for Audio Framework.
     */
    auto sink_configuration = group->GetAudioSessionCodecConfigForDirection(
            LeAudioContextType::CONVERSATIONAL,
            bluetooth::le_audio::types::kLeAudioDirectionSource);
    if (!sink_configuration.IsInvalid() &&
        sink_configuration.sample_rate > bluetooth::audio::le_audio::kSampleRate16000) {
      audio_framework_sink_config.sample_rate = sink_configuration.sample_rate;
    }

    le_audio_sink_hal_client_->Start(audio_framework_sink_config, audioSourceReceiver);
  }

  void SetGroupAllowedContextMask(int group_id, int sink_context_types,
                                  int source_context_types) override {
    log::info("group_id: {}, sink context types: {}, source context types: {}", group_id,
              sink_context_types, source_context_types);

    if (group_id == bluetooth::groups::kGroupUnknown) {
      log::warn("Unknown group_id");
      return;
    }
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::warn("group_id {} does not exist", group_id);
      return;
    }

    BidirectionalPair<AudioContexts> allowed_contexts = {
            .sink = AudioContexts(sink_context_types),
            .source = AudioContexts(source_context_types),
    };

    group->SetAllowedContextMask(allowed_contexts);
  }

  void GroupConfirmActive(int group_id) override {
    log::debug("group_id: {}", group_id);
    if (group_id == bluetooth::groups::kGroupUnknown) {
      log::warn("Unknown group_id");
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::warn("group_id {} does not exist", group_id);
      return;
    }
    group->SetActiveConfirmed(true);
    audio_dev_active_tracker_.Stop();
    audio_dev_active_tracker_history_.emplace_front(audio_dev_active_tracker_);
    audio_dev_active_tracker_.Reset();
  }

  void SetInGame(bool in_game, bool is_background) override {
    log::debug("in_game: {}, is_background: {}", in_game, is_background);
    audioContextTypeManager_->SetInGame(in_game, is_background);

    /* SetInGame is a laggy hint (ActivityManager UID importance) that can arrive up to
     * GAME_BACKGROUND_MONITOR_MS (120 s) after a game is closed. If the group is still
     * configured to GAME when the flag finally clears, force a corrective reconfiguration
     * to the resolved (non-game) context. This mirrors SetInCall(false) and covers the case
     * where the HAL sends no source-metadata update during the window (e.g. audio paused),
     * so the stale GAME config would otherwise linger. When a HAL MEDIA update already
     * corrected configuration_context_type_ away from GAME, this is a no-op. */
    if (in_game) {
      return;
    }

    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      log::debug("There is no active group");
      return;
    }

    if (defer_notify_inactive_until_stop_) {
      log::debug("Device is pending for inactive until stop.");
      return;
    }

    if (configuration_context_type_ != LeAudioContextType::GAME) {
      log::debug("configuration_context_type_ is {}, no corrective reconfig needed",
                 ToString(configuration_context_type_));
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::warn("Invalid group: {}", static_cast<int>(active_group_id_));
      return;
    }

    if (!group->IsStreaming() &&
        group->GetTargetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      log::debug("group {} is not streaming or targeting streaming, skip corrective reconfig",
                 active_group_id_);
      return;
    }

    log::info("Game ended while configured to GAME, reconfigure group {} to resolved context",
              active_group_id_);
    ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
  }

  void SetInVoiceAssistant(bool in_voice_assistant) override {
    log::debug("in_voice_assistant: {}", in_voice_assistant);
    if (!com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization()) {
      return;
    }
    if (in_voice_assistant == audioContextTypeManager_->IsInVoiceAssistant()) {
      return;
    }
    audioContextTypeManager_->SetInVoiceAssistant(in_voice_assistant);

    LeAudioDeviceGroup* group = nullptr;
    if (active_group_id_ != bluetooth::groups::kGroupUnknown) {
      group = aseGroups_.FindById(active_group_id_);
    }

    if (!group) {
      log::debug("There is no active group");
      return;
    }

    if (in_voice_assistant) {
      StopVbcCloseTimeout();
    } else {
      if (audio_receiver_state_ == AudioState::READY_TO_RELEASE) {
        StartVbcCloseTimeout();
      }
      if (group->IsStreaming() &&
          (audio_sender_state_ == AudioState::IDLE ||
           audio_sender_state_ == AudioState::READY_TO_RELEASE) &&
          (audio_receiver_state_ == AudioState::IDLE ||
           audio_receiver_state_ == AudioState::READY_TO_RELEASE)) {
        StartSuspendTimeout();
      }
    }

    auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(
                           bluetooth::le_audio::types::kLeAudioDirectionSink));
    UpdateSourceLocalMetadataContextTypes(config.second.sink);
    UpdateSinkLocalMetadataContextTypes(config.second.source);

    auto* vap_server = bluetooth::vap::GetVapServer();
    if (vap_server) {
      if (in_voice_assistant) {
        log::info("Voice Assistant session started: NotifyVaSessionStarted");
        vap_server->NotifyVaSessionStarted(GetGroupDevices(group->group_id_), true);
      } else {
        log::info("Voice Assistant session stopped: NotifyVaSessionStopped");
        vap_server->NotifyVaSessionStopped(GetGroupDevices(group->group_id_), true);
      }
    }

    if (!group->IsStreaming()) {
      log::debug("{} is not streaming", active_group_id_);
      return;
    }

    ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
  }

  void StartAudioSession(LeAudioDeviceGroup* group) {
    /* This function is called when group is not yet set to active.
     * This is why we don't have to check if session is started already.
     * Just check if it is acquired.
     */
    log::debug("");
    log::assert_that(active_group_id_ == bluetooth::groups::kGroupUnknown,
                     "Active group is not set.");
    log::assert_that(le_audio_source_hal_client_ != nullptr, "Source session not acquired");
    log::assert_that(le_audio_sink_hal_client_ != nullptr, "Sink session not acquired");

    DsaModes dsa_modes = {DsaMode::DISABLED};
    dsa_modes = group->GetAllowedDsaModes();

    /* We assume that peer device always use same frame duration */
    uint32_t frame_duration_us = 0;
    if (!current_encoder_config_.IsInvalid()) {
      frame_duration_us = current_encoder_config_.data_interval_us;
    } else if (!current_decoder_config_.IsInvalid()) {
      frame_duration_us = current_decoder_config_.data_interval_us;
    } else {
      log::assert_that(true, "Both configs are invalid");
    }

    stack::l2cap::get_interface().L2CA_SetEcosystemBaseInterval(frame_duration_us / 1250);

    // Scale by the codec frame blocks per SDU if set
    uint8_t codec_frame_blocks_per_sdu =
            group->stream_conf.stream_params.source.stream_config.codec_frames_blocks_per_sdu ?: 1;
    audio_framework_source_config.data_interval_us = frame_duration_us * codec_frame_blocks_per_sdu;

    le_audio_source_hal_client_->Start(audio_framework_source_config, audioSinkReceiver, dsa_modes);

    /* We use same frame duration for sink/source */
    audio_framework_sink_config.data_interval_us = frame_duration_us * codec_frame_blocks_per_sdu;

    /* If group supports more than 16kHz for the microphone
     * let's use that also for Audio Framework.
     *
     * Note that liblc3 decoder only supports upsampling
     * (see condition in `lc3_hr_setup_decoder``) so we will choose the
     * highest possible sample rate for the PCM to feed to Audio Framework.
     */
    const auto sink_context_types = {LeAudioContextType::CONVERSATIONAL};
    audio_framework_sink_config.sample_rate = bluetooth::audio::le_audio::kSampleRate16000;
    for (auto context_type : sink_context_types) {
      auto sink_configuration = group->GetAudioSessionCodecConfigForDirection(
              context_type, bluetooth::le_audio::types::kLeAudioDirectionSource);
      if (!sink_configuration.IsInvalid() &&
          sink_configuration.sample_rate > audio_framework_sink_config.sample_rate) {
        audio_framework_sink_config.sample_rate = sink_configuration.sample_rate;
      }
    }

    le_audio_sink_hal_client_->Start(audio_framework_sink_config, audioSourceReceiver, dsa_modes);
  }

  bool isOutputPreferenceLeAudio(const RawAddress& address) override {
    log::info("address: {}, active_group_id_: {}", address, active_group_id_);
    std::vector<RawAddress> active_leaudio_devices = GetGroupDevices(active_group_id_);
    if (std::find(active_leaudio_devices.begin(), active_leaudio_devices.end(), address) ==
        active_leaudio_devices.end()) {
      log::info("Device {} is not active for LE Audio", address);
      return false;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    log::info("active_group_id: {}, is_output_preference_le_audio_: {}", group->group_id_,
              group->is_output_preference_le_audio);
    return group->is_output_preference_le_audio;
  }

  bool isDuplexPreferenceLeAudio(const RawAddress& address) override {
    log::info("address: {}, active_group_id_: {}", address, active_group_id_);
    std::vector<RawAddress> active_leaudio_devices = GetGroupDevices(active_group_id_);
    if (std::find(active_leaudio_devices.begin(), active_leaudio_devices.end(), address) ==
        active_leaudio_devices.end()) {
      log::info("Device {} is not active for LE Audio", address);
      return false;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    log::info("active_group_id: {}, is_duplex_preference_le_audio: {}", group->group_id_,
              group->is_duplex_preference_le_audio);
    return group->is_duplex_preference_le_audio;
  }

  /* Returns true if dual mode audio is enabled and duplex preference is not LE audio.
   * Used to skip LE audio reconfiguration/preparation for calls when HFP should handle it.
   */
  bool IsPreferredProfileLeAudioInDualMode(LeAudioDeviceGroup* group) {
#ifdef __ANDROID__
    return bluetooth::os::GetSystemPropertyBool(
                   kIsDualModeAudioEnabledProperty, false) &&
           !group->is_duplex_preference_le_audio;
#else
    return false;
#endif
  }

  void groupSetAndNotifyInactive(bool autonomous_inactive) {
    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      return;
    }
    auto group = aseGroups_.FindById(active_group_id_);
    if (group) {
      group->SetActiveConfirmed(false);
    }

    auto group_id_to_close = active_group_id_;
    notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
    notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
    log::info("Group id: {}, autonomous_inactive: {}", active_group_id_, autonomous_inactive);

    StopSuspendTimeout();

    log::info("defer_notify_inactive_until_stop_: {}", defer_notify_inactive_until_stop_);

    if (!defer_notify_inactive_until_stop_) {
      //Check below when device switch happens during call and enhance if required.
      if (IsInCall()) {
        log::debug("Clear cached call updates during group In-Active");
        track_in_call_update_ = 0;
        defer_call_reconfig_ = false;
        defer_reconfig_complete_update_ = false;
        auto group = aseGroups_.FindById(active_group_id_);
        if (group) {
          group->ClearStreamingPendingTargetState();
        }
      } else {
        log::debug("Clear cached call end updates during group In-Active");
        defer_media_reconfig_ = false;
      }
      StopAudio();
      ClientAudioInterfaceRelease();
      if (autonomous_inactive) {
        callbacks_->OnGroupStatus(active_group_id_, GroupStatus::AUTONOMOUS_INACTIVE);
      } else {
        callbacks_->OnGroupStatus(active_group_id_, GroupStatus::INACTIVE);
      }
      active_group_id_ = bluetooth::groups::kGroupUnknown;
    }
  }

  bool ConfigureStream(LeAudioDeviceGroup* group, bool up_to_qos_configured) {
    log::debug("group_id: {}", group->group_id_);

    BidirectionalPair<std::vector<uint8_t>> ccids = {
            .sink = ContentControlIdKeeper::GetInstance()->GetAllCcids(
                    local_metadata_context_types_.sink),
            .source = ContentControlIdKeeper::GetInstance()->GetAllCcids(
                    local_metadata_context_types_.source)};

    group->SetPendingConfiguration();
    if (!groupStateMachine_->ConfigureStream(group, configuration_context_type_,
                                             local_metadata_context_types_, ccids,
                                             up_to_qos_configured)) {
      group->ClearPendingConfiguration();
      return false;
    }

    return true;
  }

  bool PrepareStreamForAConversational(LeAudioDeviceGroup* group) {
    log::debug("group_id: {}", group->group_id_);

    auto remote_direction = bluetooth::le_audio::types::kLeAudioDirectionSink;
    ReconfigureOrUpdateRemote(group, remote_direction);

    if (configuration_context_type_ != LeAudioContextType::CONVERSATIONAL) {
      if ((configuration_context_type_ == LeAudioContextType::GAME) && group->IsGmapEnabled()) {
        log::debug("New group is being configured for bidirectional GMAP");
      } else {
        log::error("Something went wrong {} != {} ", ToString(configuration_context_type_),
                   ToString(LeAudioContextType::CONVERSATIONAL));
        return false;
      }
    }

    log::debug("local_metadata_context_types_ sink: {}  source: {}",
               local_metadata_context_types_.sink.to_string(),
               local_metadata_context_types_.source.to_string());

    //While making groupsetactive, if call exist already, it would reconfigure to
    //conversational. But there is nothing exist in local_metadata_context_types_.
    //So set local_metadata_context_types_ to CONVERSATIONAL, which would be used
    if (local_metadata_context_types_.sink.none() &&
        local_metadata_context_types_.source.none()) {
      local_metadata_context_types_.sink.set(LeAudioContextType::CONVERSATIONAL);
      local_metadata_context_types_.source.set(LeAudioContextType::CONVERSATIONAL);
    }

    if (!ConfigureStream(group, true)) {
      log::info("Reconfiguration is needed for group {}", group->group_id_);
      initReconfiguration(group, LeAudioContextType::UNSPECIFIED);
    }
    return true;
  }

  void NotifySuspendedForGroupChange(int group_id) {
    log::info("group_id: {} audio_sender_state_ {}, audio_receiver_state_ {}", group_id,
              ToString(audio_sender_state_), ToString(audio_receiver_state_));
    if (audio_sender_state_ > AudioState::IDLE) {
      StreamSuspended(bluetooth::le_audio::types::kLeAudioDirectionSink);
      SetAudioSenderState(AudioState::IDLE);
    }

    if (audio_receiver_state_ > AudioState::IDLE) {
      StreamSuspended(bluetooth::le_audio::types::kLeAudioDirectionSource);
      SetAudioReceiverState(AudioState::IDLE);
    }

    auto group = aseGroups_.FindById(group_id);
    if (group) {
      group->SetActiveConfirmed(false);
    }
  }

  void GroupSetActive(const int group_id) override {
    log::info("group_id: {}", group_id);

    if (group_id == bluetooth::groups::kGroupUnknown) {
      if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
        callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
        /* Nothing to do */
        return;
      }

      log::info("Active group_id changed {} -> {}", active_group_id_, group_id);
      LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
      if (group) {
        group->StopConnSubrateIfNeeded();
      }

      auto group_id_to_close = active_group_id_;

      if (!group) {
        log::error("unknown group id: {}", active_group_id_);
        return;
      }

      if (group->IsEmpty()) {
        log::error("group is empty");
        return;
      }

      if (CodecManager::GetInstance()->IsUsingCodecExtensibility()) {
        group->InvalidateCachedConfigurations();
        group->ResetPreferredAudioSetConfiguration();
      }

      log::info("current state {}", ToString(group->GetState()));
      group->ClearReconfigStartPendingDirs(bluetooth::le_audio::types::kLeAudioDirectionSink |
                                           bluetooth::le_audio::types::kLeAudioDirectionSource);

      // Below to ensure CIS termination before updating to app about inactive.
      if (!group->IsReleasingOrIdle()) {
        defer_notify_inactive_until_stop_ = true;
        // Race condition between Reconfigure(due to, MetadataUpdate)
        // and groupsetactive to null
        group->ClearPendingConfiguration();
      }

      groupSetAndNotifyInactive(/* autonomous_inactive */ false);
      GroupStop(group_id_to_close);
      audioContextTypeManager_->OverrideContextTypes({AudioContexts(), AudioContexts()});
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(group_id));
      callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
      return;
    }

    if (group->NumOfConnected() == 0) {
      log::error("Group: {} is not connected anymore", static_cast<int>(group_id));
      callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
      return;
    }

    audio_dev_active_tracker_.Start(group_id);

    if (active_group_id_ != bluetooth::groups::kGroupUnknown) {
      if (active_group_id_ == group_id) {
        log::info("Group is already active: {}", static_cast<int>(active_group_id_));
        callbacks_->OnGroupStatus(active_group_id_, GroupStatus::ACTIVE);
        return;
      }

      if (CodecManager::GetInstance()->IsUsingCodecExtensibility()) {
        LeAudioDeviceGroup* current_active_group = aseGroups_.FindById(active_group_id_);
        if (!current_active_group) {
          log::error("unknown group id: {}", active_group_id_);
          return;
        }
        log::info("current_active_group: {}", current_active_group->group_id_);
        current_active_group->InvalidateCachedConfigurations();
        current_active_group->ResetPreferredAudioSetConfiguration();
      }

      log::info("switching active group to: {}", group_id);

      auto result = CodecManager::GetInstance()->UpdateActiveUnicastAudioHalClient(
              le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), false);
      log::assert_that(result, "Could not update session to codec manager");

      result = groupStateMachine_->UpdateActiveUnicastAudioHalClient(
              le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), false);
      log::assert_that(result, "Could not update session to state machine");
    }

    if (!le_audio_source_hal_client_) {
      le_audio_source_hal_client_ = LeAudioSourceAudioHalClient::AcquireUnicast();
      if (!le_audio_source_hal_client_) {
        log::error("could not acquire audio source interface");
        callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
        return;
      }
    }

    if (!le_audio_sink_hal_client_) {
      le_audio_sink_hal_client_ = LeAudioSinkAudioHalClient::AcquireUnicast();
      if (!le_audio_sink_hal_client_) {
        log::error("could not acquire audio sink interface");
        callbacks_->OnGroupStatus(group_id, GroupStatus::INACTIVE);
        return;
      }
    }

    auto result = CodecManager::GetInstance()->UpdateActiveUnicastAudioHalClient(
            le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), true);
    log::assert_that(result, "Could not update session to codec manager");

    result = groupStateMachine_->UpdateActiveUnicastAudioHalClient(
            le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), true);
    log::assert_that(result, "Could not update session to state machine");


    /* Mini policy: Try configure audio HAL sessions with most recent context.
     * If reconfiguration is not needed it means, context type is not supported.
     * If most recent scenario is not supported, try to find first supported.
     */

    log::debug("configuration_context_type_ = {}", ToString(configuration_context_type_));

    LeAudioContextType default_context_type = configuration_context_type_;
    if (!group->IsAudioSetConfigurationAvailable(default_context_type)) {
      if (group->IsAudioSetConfigurationAvailable(LeAudioContextType::UNSPECIFIED)) {
        default_context_type = LeAudioContextType::UNSPECIFIED;
      } else {
        for (LeAudioContextType context_type : kLeAudioContextAllTypesArray) {
          if (group->IsAudioSetConfigurationAvailable(context_type)) {
            default_context_type = context_type;
            break;
          }
        }
      }
    }

    /* Only update the configuration audio context and audio coding session
     * parameters if needed.
     */
    UpdateConfigAndCheckIfReconfigurationIsNeeded(group, default_context_type);

    auto previous_active_group = active_group_id_;
    log::info("Active group_id changed {} -> {}", previous_active_group, group_id);

    bool prepare_for_a_call = IsInCall() || IsInVoipCall();

    if (previous_active_group == bluetooth::groups::kGroupUnknown) {
      /* Expose audio sessions if there was no previous active group */
      StartAudioSession(group);
      active_group_id_ = group_id;

      /* For the fresh activated LeAudio device, do configuration ahead only when
       * phone is in a call.
       */
      log::info("prepare_for_a_call {}", prepare_for_a_call);
      if (prepare_for_a_call) {
        /* If dual mode is enabled and duplex preference is not LE audio,
         * no need to prepare the stream for a call. */
        if (IsPreferredProfileLeAudioInDualMode(group)) {
          log::info(
                  "Dual mode enabled and duplex preference is not LE audio, "
                  "skip PrepareStreamForAConversational for group {}",
                  group->group_id_);
        } else if (!PrepareStreamForAConversational(group)) {
          log::error("Could not configure group {} for a call", group->group_id_);
          groupSetAndNotifyInactive(/* autonomous_inactive */ false);
          return;
        }
      }

    } else {
      /* In case there was an active group. Stop the stream, but before that, set
       * the new group so the group change is correctly handled in OnStateMachineStatusReportCb
       */
      LeAudioDeviceGroup* prev_group = aseGroups_.FindById(previous_active_group);
      if (prev_group) {
        prev_group->StopConnSubrateIfNeeded();
      }

      active_group_id_ = group_id;
      log::info("switch group A to group B");
      if (prev_group && !prev_group->IsReleasingOrIdle()) {
        log::info("Previous group current state {}", ToString(prev_group->GetState()));
        defer_notify_inactive_until_stop_ = true;
        defer_notify_active_until_stop_ = true;
        // Clear pending confing to handle race condition between
        // Reconfigure(due to, MetadataUpdate) and groupsetactive
        // to other device(Mostly in case of making call active from in-active device)
        log::info("Clear pending configuration flag of previous active group");
        prev_group->ClearPendingConfiguration();
        prev_group->ClearReconfigStartPendingDirs(
                bluetooth::le_audio::types::kLeAudioDirectionSink |
                bluetooth::le_audio::types::kLeAudioDirectionSource);
        if (prev_group->IsDirectionAvailableForConfiguration(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSink) &&
            prev_group->IsDirectionAvailableForConfiguration(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSource) &&
            (audio_sender_state_ == AudioState::IDLE ||
             audio_receiver_state_ == AudioState::IDLE)) {
          SuspendedForReconfiguration();
        }
        GroupStop(previous_active_group);
      } else {
        log::info(" Previous group not streaming");
        NotifySuspendedForGroupChange(previous_active_group);
        GroupStop(previous_active_group);
        /* Note: On purpose we are not sending INACTIVE status up to Java, because previous active
         * group will be provided in ACTIVE status. This is in order to have single call to audio
         * framework
         * If group become active while phone call, let's configure it right away up to
         * the QoS configured state so when audio framework resumes the stream,
         * only Enable will left.
         * Otherwise, if there is group switch, let's move ASEs to Configured state.
         */
        if (!ConfigureStream(group, prepare_for_a_call)) {
          log::info("Could not configure group {}", group->group_id_);
        }
      }
    }
    log::info("defer_notify_active_until_stop_: {}", defer_notify_active_until_stop_);
    auto const& group_config_preference = group->GetPreferredAudioSetConfiguration();
    UpdateCodecConfigPreferenceToHal(group_config_preference.source.get(),
                                     group_config_preference.sink.get());

    if (!defer_notify_active_until_stop_) {
      CheckAndNotifyGroupActive(active_group_id_);
    }
  }

  void SetEnableState(const RawAddress& address, bool enabled) override {
    log::info("{}: {}", address, enabled ? "enabled" : "disabled");
    auto leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (leAudioDevice == nullptr) {
      log::warn("{} is null", address);
      return;
    }

    auto group_id = leAudioDevice->group_id_;
    auto group = aseGroups_.FindById(group_id);
    if (group == nullptr) {
      log::warn("Group {} is not available", group_id);
      return;
    }

    if (enabled) {
      group->Enable(app_id_);
    } else {
      group->Disable(app_id_);
    }
  }

  void RemoveDevice(const RawAddress& address) override {
    log::info(": {}", address);
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      return;
    }
    if (leAudioDevice->GetConnectionState() == DeviceConnectState::REMOVING) {
      log::warn("Device already being removed");
      return;
    }
    /* Remove device from the background connect if it is there */
    log::warn("Cancelling Gatt conn for both Direct and Background");
    BTA_GATTC_CancelOpen(app_id_, address, true);
    BTA_GATTC_CancelOpen(app_id_, address, false);
    btif_storage_set_leaudio_autoconnect(address, false);

    log::info("{}, state: {}", address,
              bluetooth::common::ToString(leAudioDevice->GetConnectionState()));
    auto connection_state = leAudioDevice->GetConnectionState();
    switch (connection_state) {
      case DeviceConnectState::REMOVING:
        /* Just return, and let device disconnect */
        return;
      case DeviceConnectState::CONNECTED:
      case DeviceConnectState::CONNECTED_AUTOCONNECT_GETTING_READY:
      case DeviceConnectState::CONNECTED_BY_USER_GETTING_READY: {
        /* ACL exist in this case, disconnect and mark as removing */
        log::info("device group id {} active group id {}", leAudioDevice->group_id_,
                  active_group_id_);
        if (leAudioDevice->group_id_ == active_group_id_) {
          log::warn("Set device inactive before removing.");
          groupSetAndNotifyInactive(false);
        }
        Disconnect(address);
      }
        [[fallthrough]];
      case DeviceConnectState::DISCONNECTING:
      case DeviceConnectState::DISCONNECTING_AND_RECOVER:
        /* Device is disconnecting, just mark it shall be removed after all. */
        leAudioDevice->SetConnectionState(DeviceConnectState::REMOVING);
        return;
      case DeviceConnectState::CONNECTING_AUTOCONNECT:
        /* Fallthrough as for AUTOCONNECT it might be that device is doing direct connect
         * in case of previous connection timeout.
         */
      case DeviceConnectState::CONNECTING_BY_USER:
        BTA_GATTC_CancelOpen(app_id_, address, true);
        leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);
        break;
      case DeviceConnectState::DISCONNECTED:
        /* Do nothing, just remove device  */
        break;
    }

    /* Remove the group assignment if not yet removed. It might happen that the
     * group module has already called the appropriate callback and we have
     * already removed the group assignment.
     */
    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      auto group = aseGroups_.FindById(leAudioDevice->group_id_);
      if (leAudioDevice->group_id_ == active_group_id_ && (group->Size() == 1)) {
        log::warn("Set device inactive before removing.");
        groupSetAndNotifyInactive(false);
      }
      group_remove_node(group, address, true);
    }

    leAudioDevices_.Remove(address);
  }

  void Connect(const RawAddress& address) override {
    log::info(": {}", address);

    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      if (!get_security_client_interface().BTM_IsBonded(address, BT_TRANSPORT_LE)) {
        log::error("Connecting  {} when not bonded", address);
        callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
        bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
                0, address, ConnectionState::CONNECTED,
                bluetooth::le_audio::ConnectionStatus::FAILED_CONNECT_UNBONDED_DEV);
        return;
      }
      leAudioDevices_.Add(address, DeviceConnectState::CONNECTING_BY_USER);
    } else {
      auto current_connect_state = leAudioDevice->GetConnectionState();
      if ((current_connect_state == DeviceConnectState::CONNECTED) ||
          (current_connect_state == DeviceConnectState::CONNECTING_BY_USER)) {
        log::error("Device {} is in invalid state: {}", leAudioDevice->address_,
                   bluetooth::common::ToString(current_connect_state));

        return;
      }

      if (current_connect_state == DeviceConnectState::CONNECTED_AUTOCONNECT_GETTING_READY) {
        log::info("{} already connected, getting profile ready", leAudioDevice->address_);
        leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTED_BY_USER_GETTING_READY);
        return;
      }

      if (current_connect_state == DeviceConnectState::CONNECTED_BY_USER_GETTING_READY) {
        log::info("{} already connected by the user, silent ignore, stay tuned",
                  leAudioDevice->address_);
        return;
      }

      if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
        auto group = GetGroupIfEnabled(leAudioDevice->group_id_);
        if (!group) {
          log::warn("{}, trying to connect to disabled group id {}", address,
                    leAudioDevice->group_id_);
          callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
          bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
                  leAudioDevice->group_id_, address, ConnectionState::CONNECTED,
                  bluetooth::le_audio::ConnectionStatus::FAILED_CONNECT_DISABLING_GROUP);
          return;
        }
      }

      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTING_BY_USER);

      bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
              leAudioDevice->group_id_, address, ConnectionState::CONNECTING,
              bluetooth::le_audio::ConnectionStatus::SUCCESS);
    }

    BTA_GATTC_Open(app_id_, address, BTM_BLE_DIRECT_CONNECTION);
  }

  std::vector<RawAddress> GetGroupDevices(const int group_id) override {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    std::vector<RawAddress> all_group_device_addrs;

    if (group != nullptr) {
      LeAudioDevice* leAudioDevice = group->GetFirstDevice();
      while (leAudioDevice) {
        all_group_device_addrs.push_back(leAudioDevice->address_);
        leAudioDevice = group->GetNextDevice(leAudioDevice);
      };
    }

    return all_group_device_addrs;
  }

  /* Restore paired device from storage to recreate groups */
  void AddFromStorage(const RawAddress& address, bool autoconnect,
                      std::optional<int> sink_audio_location,
                      std::optional<int> source_audio_location, int sink_supported_context_types,
                      int source_supported_context_types, int ascs_feature_flags,
                      const std::vector<uint8_t>& handles, const std::vector<uint8_t>& sink_pacs,
                      const std::vector<uint8_t>& source_pacs, const std::vector<uint8_t>& ases,
                      const std::vector<uint8_t>& gmap) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);

    if (leAudioDevice) {
      log::error("Device is already loaded. Nothing to do.");
      return;
    }

    log::info(
            "restoring: {}, autoconnect {}, sink_audio_location: {}, "
            "source_audio_location: {}, sink_supported_context_types : 0x{:04x}, "
            "source_supported_context_types 0x{:04x}, ascs_feature_flags: {:#x}",
            address, autoconnect,
            sink_audio_location ? std::to_string(sink_audio_location.value()) : "none",
            source_audio_location ? std::to_string(source_audio_location.value()) : "none",
            sink_supported_context_types, source_supported_context_types, ascs_feature_flags);

    leAudioDevices_.Add(address, DeviceConnectState::DISCONNECTED);
    leAudioDevice = leAudioDevices_.FindByAddress(address);
    leAudioDevice->ascs_feature_flags_ = ascs_feature_flags;

    int group_id =
            DeviceGroups::Get()->GetGroupId(address, bluetooth::le_audio::uuid::kCapServiceUuid);
    if (group_id != bluetooth::groups::kGroupUnknown) {
      group_add_node(group_id, address);
    }

    BidirectionalPair<AudioContexts> supported_contexts = {
            .sink = AudioContexts(sink_supported_context_types),
            .source = AudioContexts(source_supported_context_types),
    };

    leAudioDevice->SetSupportedContexts(supported_contexts);

    /* Use same as supported ones for now. */
    leAudioDevice->SetAvailableContexts(supported_contexts);

    if (!DeserializeHandles(leAudioDevice, handles)) {
      log::warn("Could not load Handles");
    }

    if (sink_audio_location) {
      leAudioDevice->audio_locations_.sink->value = sink_audio_location.value();
    }

    if (source_audio_location) {
      leAudioDevice->audio_locations_.source->value = source_audio_location.value();
    }

    if (!DeserializeSinkPacs(leAudioDevice, sink_pacs)) {
      /* If PACs are invalid, just say whole cache is invalid */
      leAudioDevice->known_service_handles_and_capa_ = false;
      log::warn("Could not load sink pacs");
    }

    if (!DeserializeSourcePacs(leAudioDevice, source_pacs)) {
      /* If PACs are invalid, just say whole cache is invalid */
      leAudioDevice->known_service_handles_and_capa_ = false;
      log::warn("Could not load source pacs");
    }

    if (!DeserializeAses(leAudioDevice, ases)) {
      /* If ASEs are invalid, just say whole cache is invalid */
      leAudioDevice->known_service_handles_and_capa_ = false;
      log::warn("Could not load ases");
    }

    /* Presence of PAC characteristic for a direction means support for that direction */
    if (leAudioDevice->audio_locations_.source &&
        (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSource) > 0)) {
      leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSource;
    }
    if (leAudioDevice->audio_locations_.sink &&
        (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSink) > 0)) {
      leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSink;
      callbacks_->OnSinkAudioLocationAvailable(leAudioDevice->address_,
                                               leAudioDevice->audio_locations_.sink->value);
    }

    if (gmap.size() != 0) {
      leAudioDevice->gmap_client_ = std::make_unique<GmapClient>(leAudioDevice->address_);
      if (!le_audio::DeserializeGmap(leAudioDevice->gmap_client_.get(), gmap)) {
        leAudioDevice->gmap_client_.reset();
        log::warn("Invalid GMAP storage for {}", leAudioDevice->address_);
      }
    }

    //For BT reboot cases, remotes need PACS discover.
    leAudioDevice->known_service_handles_and_capa_ = false;
    btif_storage_leaudio_clear_service_data(address);

    leAudioDevice->autoconnect_flag_ = autoconnect;
    /* When adding from storage, make sure that autoconnect is used
     * by all the devices in the group.
     */
    leAudioDevices_.SetInitialGroupAutoconnectState(group_id, app_id_, autoconnect);
  }

  bool GetHandlesForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);
    return SerializeHandles(leAudioDevice, out);
  }

  bool GetGmapForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);
    return SerializeGmap(leAudioDevice->gmap_client_.get(), out);
  }

  bool GetSinkPacsForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);
    return SerializeSinkPacs(leAudioDevice, out);
  }

  bool GetSourcePacsForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);
    return SerializeSourcePacs(leAudioDevice, out);
  }

  bool GetAsesForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);

    return SerializeAses(leAudioDevice, out);
  }

  void BackgroundConnectIfNeeded(LeAudioDevice* leAudioDevice) {
    if (!leAudioDevice->autoconnect_flag_ ||
        leAudioDevice->GetConnectionState() != DeviceConnectState::DISCONNECTED) {
      log::debug("Device {} not in the background connect", leAudioDevice->address_);
      return;
    }
    AddToBackgroundConnectCheckGroupConnected(leAudioDevice);
  }

  void Disconnect(const RawAddress& address) override {
    log::info(": {}", address);
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);

    if (!leAudioDevice) {
      log::warn("leAudioDevice not connected ( {} )", address);
      callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
      return;
    }

    auto connection_state = leAudioDevice->GetConnectionState();
    log::info("{}, state: {}", address, bluetooth::common::ToString(connection_state));

    switch (connection_state) {
      case DeviceConnectState::CONNECTING_BY_USER:
        /* Timeout happen on the Java layer. Device probably not in the range.
         * Cancel just direct connection and keep background if it is there.
         */
        BTA_GATTC_CancelOpen(app_id_, address, true);
        leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);

        /* If this is a device which is a part of the group which is connected,
         * lets start backgroup connect
         */
        BackgroundConnectIfNeeded(leAudioDevice);
        return;
      case DeviceConnectState::CONNECTED: {
        /* User is disconnecting the device, we shall remove the autoconnect
         * flag for this device and all others if not TA is used
         */

        /* Make sure ACL is disconnected to avoid reconnecting immediately
         * when autoconnect with TA reconnection mechanism is used.
         */
        bool force_acl_disconnect = leAudioDevice->autoconnect_flag_;

        auto group = aseGroups_.FindById(leAudioDevice->group_id_);
        if (group) {
          /* If group is Streaming or is in transition for Streaming - lets stop it
           * and mark device to disconnect when stream is closed
           */
          if (group->IsStreaming() || !group->IsReleasingOrIdle()) {
            log::debug("group_id {} needs to stop streaming before {} disconnection",
                       group->group_id_, leAudioDevice->address_);
            leAudioDevice->closing_stream_for_disconnection_ = true;
            SetAudioSenderState(AudioState::READY_TO_RELEASE);
            groupStateMachine_->StopStream(group);
            return;
          }

          if (group->IsReleasing()) {
            log::debug("group_id {} needs to stop streaming before {} disconnection",
                       group->group_id_, leAudioDevice->address_);
            /* Stream is releasing, wait till it is completed and then disconnect ACL. */
            leAudioDevice->closing_stream_for_disconnection_ = true;
            return;
          }

          force_acl_disconnect &= group->IsEnabled();
        }

        DisconnectDevice(leAudioDevice, force_acl_disconnect);
      }
        return;
      case DeviceConnectState::CONNECTED_BY_USER_GETTING_READY:
        /* Timeout happen on the Java layer before native got ready with the
         * device */
        DisconnectDevice(leAudioDevice);
        return;
      case DeviceConnectState::CONNECTED_AUTOCONNECT_GETTING_READY:
        /* Java is not aware about autoconnect actions,
         * therefore this should not happen.
         */
        log::warn("Should not happen - disconnect device");
        DisconnectDevice(leAudioDevice);
        return;
      case DeviceConnectState::DISCONNECTED:
      case DeviceConnectState::DISCONNECTING:
      case DeviceConnectState::DISCONNECTING_AND_RECOVER:
      case DeviceConnectState::CONNECTING_AUTOCONNECT:
      case DeviceConnectState::REMOVING:
        log::warn("{}, invalid state {}", address, bluetooth::common::ToString(connection_state));
        return;
    }
  }

  void DisconnectDevice(LeAudioDevice* leAudioDevice, bool acl_force_disconnect = false,
                        bool recover = false) {
    if (leAudioDevice->conn_id_ == GATT_INVALID_CONN_ID) {
      return;
    }

    if (leAudioDevice->GetConnectionState() != DeviceConnectState::REMOVING) {
      leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTING);
    }

    BtaGattQueue::Clean(leAudioDevice->conn_id_);

    /* Remote in bad state, force ACL Disconnection. */
    if (acl_force_disconnect) {
      leAudioDevice->DisconnectAcl();
      if (recover) {
        leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTING_AND_RECOVER);
      }
    } else {
      BTA_GATTC_Close(leAudioDevice->conn_id_);
    }
  }

  void DeregisterNotifications(LeAudioDevice* leAudioDevice) {
    /* GATTC will omit not registered previously handles */
    for (auto pac_tuple : leAudioDevice->snk_pacs_) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           std::get<0>(pac_tuple).val_hdl);
    }
    for (auto pac_tuple : leAudioDevice->src_pacs_) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           std::get<0>(pac_tuple).val_hdl);
    }

    if (leAudioDevice->audio_locations_.sink) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           leAudioDevice->audio_locations_.sink->handles.val_hdl);
    }
    if (leAudioDevice->audio_locations_.source) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           leAudioDevice->audio_locations_.source->handles.val_hdl);
    }
    if (leAudioDevice->audio_avail_hdls_.val_hdl != 0) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           leAudioDevice->audio_avail_hdls_.val_hdl);
    }
    if (leAudioDevice->audio_supp_cont_hdls_.val_hdl != 0) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           leAudioDevice->audio_supp_cont_hdls_.val_hdl);
    }
    if (leAudioDevice->ctp_hdls_.val_hdl != 0) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_,
                                           leAudioDevice->ctp_hdls_.val_hdl);
    }

    for (struct ase& ase : leAudioDevice->ases_) {
      BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_, ase.hdls.val_hdl);
    }
  }

  void handleInitialCtpCccRead(LeAudioDevice* leAudioDevice, uint16_t len, const uint8_t* value) {
    if (!leAudioDevice->known_service_handles_and_capa_) {
      log::warn("CCC read completed for {}, but handles no longer valid", leAudioDevice->address_);
      return;
    }

    if (len != 2) {
      log::error("Could not read CCC for {}, disconnecting", leAudioDevice->address_);
      instance->Disconnect(leAudioDevice->address_);
      return;
    }

    uint16_t val = *(const uint16_t*)value;
    if (val == 0) {
      log::warn("{} forgot CCC values. Re-subscribing", leAudioDevice->address_);
      RegisterKnownNotifications(leAudioDevice, false, true);
      return;
    }

    log::verbose("{}, ASCS ctp ccc: {:#x}", leAudioDevice->address_, val);
    connectionReady(leAudioDevice);
  }

  /* This is a generic read/notify/indicate handler for gatt. Here messages
   * are dispatched to correct elements e.g. ASEs, PACs, audio locations etc.
   */
  void LeAudioCharValueHandle(tCONN_ID conn_id, uint16_t hdl, uint16_t len, const uint8_t* value,
                              bool notify = false) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    struct ase* ase;

    if (!leAudioDevice) {
      log::error("no leAudioDevice assigned to connection id: {}", conn_id);
      return;
    }

    ase = leAudioDevice->GetAseByValHandle(hdl);
    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);
    if (ase) {
      groupStateMachine_->ProcessGattNotifEvent(value, len, ase, leAudioDevice, group);
      return;
    }

    /* Initial CCC read to check if remote device properly keeps CCC values */
    if (hdl == leAudioDevice->ctp_hdls_.ccc_hdl) {
      handleInitialCtpCccRead(leAudioDevice, len, value);
      return;
    }

    if (hdl == leAudioDevice->ascs_feature_hdls_.val_hdl) {
      if (len == 0) {
        log::error("Invalid ASCS feature length {}", len);
        return;
      }
      leAudioDevice->ascs_feature_flags_ = value[0];

      if (notify) {
        btif_storage_set_leaudio_ascs_feature_flags(leAudioDevice->address_,
                                                    leAudioDevice->ascs_feature_flags_);
      }
      return;
    }

    auto snk_pac_ent =
            std::find_if(leAudioDevice->snk_pacs_.begin(), leAudioDevice->snk_pacs_.end(),
                         [&hdl](auto& pac_ent) { return std::get<0>(pac_ent).val_hdl == hdl; });
    if (snk_pac_ent != leAudioDevice->snk_pacs_.end()) {
      std::vector<struct bluetooth::le_audio::types::acs_ac_record> pac_recs;

      /* Guard consistency of PAC records structure */
      if (!bluetooth::le_audio::client_parser::pacs::ParsePacs(pac_recs, len, value)) {
        log::error("Sink PACs corrupted");
        return;
      }

      log::info("Registering sink PACs");
      leAudioDevice->RegisterPACs(&std::get<1>(*snk_pac_ent), &pac_recs);

      /* Cached audio set configurations should be considered invalid when
       * PACs are updated.
       */
      if (group) {
        /* Changes in PAC record channel counts may change the strategy */
        group->InvalidateGroupStrategy();
        group->InvalidateCachedConfigurations();
      }
      if (notify) {
        btif_storage_leaudio_update_pacs_bin(leAudioDevice->address_);
      }
      return;
    }

    auto src_pac_ent =
            std::find_if(leAudioDevice->src_pacs_.begin(), leAudioDevice->src_pacs_.end(),
                         [&hdl](auto& pac_ent) { return std::get<0>(pac_ent).val_hdl == hdl; });
    if (src_pac_ent != leAudioDevice->src_pacs_.end()) {
      std::vector<struct bluetooth::le_audio::types::acs_ac_record> pac_recs;

      /* Guard consistency of PAC records structure */
      if (!bluetooth::le_audio::client_parser::pacs::ParsePacs(pac_recs, len, value)) {
        log::error("Source PACs corrupted");
        return;
      }

      log::info("Registering source PACs");
      leAudioDevice->RegisterPACs(&std::get<1>(*src_pac_ent), &pac_recs);

      /* Cached audio set configurations should be considered invalid when
       * PACs are updated.
       */
      if (group) {
        /* Changes in PAC record channel counts may change the strategy */
        group->InvalidateGroupStrategy();
        group->InvalidateCachedConfigurations();
      }
      if (notify) {
        btif_storage_leaudio_update_pacs_bin(leAudioDevice->address_);
      }
      return;
    }

    if (leAudioDevice->audio_locations_.sink &&
        hdl == leAudioDevice->audio_locations_.sink->handles.val_hdl) {
      AudioLocations snk_audio_locations;
      bluetooth::le_audio::client_parser::pacs::ParseAudioLocations(snk_audio_locations, len,
                                                                    value);

      /* Value may not change */
      if (leAudioDevice->audio_locations_.sink->value !=
          bluetooth::le_audio::codec_spec_conf::kLeAudioLocationUninitialized) {
        log::warn("{} Audio location already set {} , new value : {}", leAudioDevice->address_,
                  leAudioDevice->audio_locations_.sink->value.to_ulong(),
                  snk_audio_locations.to_ulong());
        return;
      }

      /* Presence of PAC characteristic for source means support for source
       * audio location. Value of 0x00000000 means mono/unspecified
       */

      if (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSink) > 0) {
        leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSink;
      }
      leAudioDevice->audio_locations_.sink->value = snk_audio_locations;

      callbacks_->OnSinkAudioLocationAvailable(leAudioDevice->address_, snk_audio_locations);

      if (notify) {
        btif_storage_set_leaudio_sink_audio_location(
                leAudioDevice->address_, leAudioDevice->audio_locations_.sink->value.to_ulong());
        if (group && group->IsReleasingOrIdle()) {
          UpdateLocationsAndContextsAvailability(group);
        }
      }
    } else if (leAudioDevice->audio_locations_.source &&
               hdl == leAudioDevice->audio_locations_.source->handles.val_hdl) {
      AudioLocations src_audio_locations;
      bluetooth::le_audio::client_parser::pacs::ParseAudioLocations(src_audio_locations, len,
                                                                    value);

      /* Value may not change */
      if (leAudioDevice->audio_locations_.source->value !=
          bluetooth::le_audio::codec_spec_conf::kLeAudioLocationUninitialized) {
        log::warn("{} Audio location already set {} , new value : {}", leAudioDevice->address_,
                  leAudioDevice->audio_locations_.source->value.to_ulong(),
                  src_audio_locations.to_ulong());
        return;
      }

      /* Presence of PAC characteristic for source means support for source
       * audio location. Value of 0x00000000 means mono/unspecified
       */
      if (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSource) > 0) {
        leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSource;
      }
      leAudioDevice->audio_locations_.source->value = src_audio_locations;

      if (notify) {
        btif_storage_set_leaudio_source_audio_location(
                leAudioDevice->address_, leAudioDevice->audio_locations_.source->value.to_ulong());
        if (group && group->IsReleasingOrIdle()) {
          UpdateLocationsAndContextsAvailability(group);
        }
      }
    } else if (hdl == leAudioDevice->audio_avail_hdls_.val_hdl) {
      BidirectionalPair<AudioContexts> contexts;
      if (!bluetooth::le_audio::client_parser::pacs::ParseAvailableAudioContexts(contexts, len,
                                                                                 value)) {
        return;
      }

      AudioContexts current_group_contexts;

      if (group) {
        current_group_contexts = group->GetAvailableContexts();
      }

      leAudioDevice->SetAvailableContexts(contexts);
      btif_storage_set_leaudio_supported_context_types(
          leAudioDevice->address_, contexts.sink.value(),
          contexts.source.value());
      if (!group) {
        return;
      }

      if (com_android_bluetooth_flags_leaudio_fix_update_available_context_type()) {
        /* Whenever context type change, notify user about that.
         * Note: GetAvailableContexts() add streaming context as well
         */
        UpdateLocationsAndContextsAvailability(
                group, current_group_contexts != group->GetAvailableContexts());
      }

      if (group->IsInTransition()) {
        /* Group is in transition.
         * if group is going to stream, schedule attaching the device to the
         * group.
         */

        if (group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
          AttachToStreamingGroupIfNeeded(leAudioDevice);
        }
        return;
      }

      if (!com_android_bluetooth_flags_leaudio_fix_update_available_context_type()) {
        /* Whenever context type change, notify user about that.
         * Note: GetAvailableContexts() add streaming context as well
         */
        UpdateLocationsAndContextsAvailability(
                group, current_group_contexts != group->GetAvailableContexts());
      }

      if (!group->IsStreaming()) {
        return;
      }

      AttachToStreamingGroupIfNeeded(leAudioDevice);

    } else if (hdl == leAudioDevice->audio_supp_cont_hdls_.val_hdl) {
      BidirectionalPair<AudioContexts> supp_audio_contexts;
      if (bluetooth::le_audio::client_parser::pacs::ParseSupportedAudioContexts(supp_audio_contexts,
                                                                                len, value)) {
        /* Just store if for now */
        leAudioDevice->SetSupportedContexts(supp_audio_contexts);
      }
    } else if (hdl == leAudioDevice->ctp_hdls_.val_hdl) {
      groupStateMachine_->ProcessGattCtpNotification(group, leAudioDevice, value, len);
    } else if (hdl == leAudioDevice->tmap_role_hdl_) {
      bluetooth::le_audio::client_parser::tmap::ParseTmapRole(leAudioDevice->tmap_role_, len,
                                                              value);
    } else if (leAudioDevice->gmap_client_ != nullptr &&
               hdl == leAudioDevice->gmap_client_->getRoleHandle()) {
      leAudioDevice->gmap_client_->parseAndSaveGmapRole(len, value);
      btif_storage_leaudio_update_gmap_bin(leAudioDevice->address_);
    } else if (leAudioDevice->gmap_client_ != nullptr &&
               hdl == leAudioDevice->gmap_client_->getUGTFeatureHandle()) {
      leAudioDevice->gmap_client_->parseAndSaveUGTFeature(len, value);
      btif_storage_leaudio_update_gmap_bin(leAudioDevice->address_);
    } else {
      log::error("Unknown attribute read: 0x{:x}", hdl);
    }
  }

  void OnGattReadRsp(tCONN_ID conn_id, tGATT_STATUS /*status*/, uint16_t hdl, uint16_t len,
                     uint8_t* value, void* /*data*/) {
    LeAudioCharValueHandle(conn_id, hdl, len, value);
  }

  LeAudioDeviceGroup* GetGroupIfEnabled(int group_id) {
    auto group = aseGroups_.FindById(group_id);
    if (group == nullptr) {
      log::info("Group {} does not exist", group_id);
      return nullptr;
    }
    if (!group->IsEnabled()) {
      log::info("Group {} is disabled", group_id);
      return nullptr;
    }
    return group;
  }

  void AddToBackgroundConnectCheckGroupConnected(LeAudioDevice* leAudioDevice) {
    /* If device belongs to streaming group, add it on allow list */
    auto address = leAudioDevice->address_;
    auto group = GetGroupIfEnabled(leAudioDevice->group_id_);
    if (group == nullptr) {
      log::info("Group {} is invalid or disabled", leAudioDevice->group_id_);
      return;
    }
    leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTING_AUTOCONNECT);

    /* Cancel previous bakcground connect */
    BTA_GATTC_CancelOpen(app_id_, address, false);
    if (group->IsAnyDeviceConnected()) {
      log::info("Group {} in connected state. Adding {} to allow list", leAudioDevice->group_id_,
                address);
      BTA_GATTC_Open(app_id_, address, BTM_BLE_BKG_CONNECT_ALLOW_LIST);
    } else {
      log::info("Adding {} to background connect", address);
      BTA_GATTC_Open(app_id_, address, BTM_BLE_BKG_CONNECT_TARGETED_ANNOUNCEMENTS);
    }
  }

  static void lockConnParamsForStreaming(LeAudioDevice* leAudioDevice) {
    // Lock the aggressive connection parameter to speed up audio transfer to buds
    // in case of user takes the buds out of the case for active music or an incoming voice call
    // Unlock when ASE is in streaming or timeout to unlock the ble connection parameters
    // if current conn interval is greater than aggressive parameters, no need to lock
    uint16_t currConnInterval =
            stack::l2cap::get_interface().L2CA_GetBleConnInterval(leAudioDevice->address_);
    if (currConnInterval > LeConnectionParameters::GetMaxConnIntervalAggressive()) {
      return;
    }
    log::info(
            "{}, lock conn params for conn/stream and unlock when streaming or timeout,"
            ", current conn interval={}",
            leAudioDevice->address_, currConnInterval);
    if (!alarm_is_scheduled(leAudioDevice->update_to_relaxed_conn_interval_timer)) {
      stack::l2cap::get_interface().L2CA_LockBleConnParamsForProfileConnection(
              leAudioDevice->address_, true);
      // After locking the parameters, update with the relaxed value,
      // but this updating will be blocked and save the relaxed value.
      // Then timeout will update the parameters to the relaxed.
      stack::l2cap::get_interface().L2CA_UpdateBleConnParams(
              leAudioDevice->address_, LeConnectionParameters::GetMinConnIntervalRelaxed(),
              LeConnectionParameters::GetMaxConnIntervalRelaxed(),
              BTM_BLE_CONN_PERIPHERAL_LATENCY_DEF, BTM_BLE_CONN_TIMEOUT_DEF, 0, 0);

      alarm_set_on_mloop(
              leAudioDevice->update_to_relaxed_conn_interval_timer,
              kAudioUpdateRelaxedConnIntervalTimeoutMs,
              [](void* data) {
                LeAudioDevice* leaDev = (LeAudioDevice*)data;
                if (leaDev != nullptr) {
                  log::info("address {}, update_to_relaxed_conn_interval_timer timeout",
                            leaDev->address_);
                  stack::l2cap::get_interface().L2CA_LockBleConnParamsForProfileConnection(
                          leaDev->address_, false);
                }
              },
              leAudioDevice);
    }
  }

  // when ASE is in streaming, unlock the ble connection parameters
  static void unlockConnParamsForStreaming(LeAudioDeviceGroup* group) {
    if (group == nullptr) {
      return;
    }
    LeAudioDevice* leAudioDevice = group->GetFirstDevice();
    while (leAudioDevice) {
      if (alarm_is_scheduled(leAudioDevice->update_to_relaxed_conn_interval_timer)) {
        uint16_t currConnInterval =
                stack::l2cap::get_interface().L2CA_GetBleConnInterval(leAudioDevice->address_);
        log::info("{}, unlock conn params for conn/stream, current conn interval={}.",
                  leAudioDevice->address_, currConnInterval);
        alarm_cancel(leAudioDevice->update_to_relaxed_conn_interval_timer);

        if (leAudioDevice->subrate_state_ == SubrateState::DISABLED) {
          stack::l2cap::get_interface().L2CA_UpdateBleConnParams(
                  leAudioDevice->address_, currConnInterval, currConnInterval,
                  BTM_BLE_CONN_PERIPHERAL_LATENCY_DEF, BTM_BLE_CONN_TIMEOUT_DEF, 0, 0);
        }
        stack::l2cap::get_interface().L2CA_LockBleConnParamsForProfileConnection(
                leAudioDevice->address_, false);
      }
      leAudioDevice = group->GetNextDevice(leAudioDevice);
    };
  }

  void OnGattConnected(tGATT_STATUS status, tCONN_ID conn_id, AppId app_id, RawAddress address,
                       tBT_TRANSPORT transport) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);

    log::info("{}, conn_id=0x{:04x}, transport={}, status={} (0x{:02x})", address, conn_id,
              bt_transport_text(transport), gatt_status_text(status), status);

    if (transport != BT_TRANSPORT_LE) {
      log::warn("Only LE connection is allowed (transport {})", bt_transport_text(transport));
      BTA_GATTC_Close(conn_id);
      return;
    }

    if (!leAudioDevice) {
      return;
    }

    if (leAudioDevice->conn_id_ != GATT_INVALID_CONN_ID) {
      log::debug("Already connected {}, conn_id=0x{:04x}", address, leAudioDevice->conn_id_);
      /* Re-notify the upper layer in case it lost its state due to an
       * unbond+rebond race where the Java state machine was recreated with
       * group_id=-1 while the stack kept the live conn_id. Only do this when
       * the device is fully connected — during the getting-ready phase a
       * duplicate OPEN_EVT can arrive (from the background-connect
       * re-registration in this same handler), and sending CONNECTED early
       * would cause the Java state machine to log "bad state" when the real
       * CONNECTED callback arrives after encryption/service-discovery. */
      if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown &&
          leAudioDevice->GetConnectionState() == DeviceConnectState::CONNECTED) {
        callbacks_->OnGroupNodeStatus(address, leAudioDevice->group_id_,
                                      GroupNodeStatus::ADDED);
        callbacks_->OnConnectionState(ConnectionState::CONNECTED, address);
      }
      return;
    }

    if (status != GATT_SUCCESS) {
      /* Clear current connection request and let it be set again if needed */
      BTA_GATTC_CancelOpen(app_id_, address, false);

      auto conn_state = leAudioDevice->GetConnectionState();

      /* When connection was not triggered by AUTOCONNECT mechanism, we need to inform upper layer
       * about DISCONNECTED state */
      if (conn_state != DeviceConnectState::CONNECTING_AUTOCONNECT) {
        /* Notify java about connection failure */
        log::error("Failed to connect to LeAudio leAudioDevice, status: 0x{:02x}", status);
        callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
        bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
                leAudioDevice->group_id_, address, ConnectionState::CONNECTED,
                bluetooth::le_audio::to_atom_gatt_status(status));
      }

      /* autoconnect connection failed, that's ok */
      if (status != GATT_ILLEGAL_PARAMETER &&
          (conn_state == DeviceConnectState::CONNECTING_AUTOCONNECT ||
           leAudioDevice->autoconnect_flag_)) {
        log::info("Device not available now, do background connect.");
        leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);
        AddToBackgroundConnectCheckGroupConnected(leAudioDevice);
        return;
      }

      leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);
      return;
    }

    /* To be a Unicast Source device, this device shall be a Central device. */
    tHCI_ROLE role;
    auto role_status =
            get_btm_client_interface().link_policy.BTM_GetRole(address, BT_TRANSPORT_LE, &role);
    if (role_status != tBTM_STATUS::BTM_SUCCESS || role != HCI_ROLE_CENTRAL) {
      log::warn("Unicast client is not available for this connection. {}, status: {}, AclRole: {}",
                address, btm_status_text(role_status), hci_role_text(role));
      BTA_GATTC_Close(conn_id);
      return;
    }

    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      auto group = GetGroupIfEnabled(leAudioDevice->group_id_);
      if (group == nullptr) {
        BTA_GATTC_CancelOpen(app_id_, address, false);

        log::warn("LeAudio profile is disabled for group_id: {}. {} is not connected",
                  leAudioDevice->group_id_, address);
        return;
      }
    }

    leAudioDevice->client_if_ = app_id;
    leAudioDevice->conn_id_ = conn_id;

    BtaGattQueue::Clean(conn_id);

    /* Remove device from the background connect (it might be either Allow list
     * or TA) and add it again with BTM_BLE_BKG_CONNECT_TARGETED_ANNOUNCEMENTS.
     * In case it is TA, we are sure that device will not be in the allow list
     * for other applications which are using background connect.
     */
    BTA_GATTC_CancelOpen(app_id_, address, false);
    BTA_GATTC_Open(app_id_, address, BTM_BLE_BKG_CONNECT_TARGETED_ANNOUNCEMENTS);

    get_btm_client_interface().peer.BTM_RequestPeerSCA(leAudioDevice->address_, transport);

    if (leAudioDevice->GetConnectionState() == DeviceConnectState::CONNECTING_AUTOCONNECT) {
      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTED_AUTOCONNECT_GETTING_READY);
    } else {
      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTED_BY_USER_GETTING_READY);
    }

    lockConnParamsForStreaming(leAudioDevice);

    if (get_security_client_interface().BTM_SecIsLeSecurityPending(address)) {
      /* if security collision happened, wait for encryption done p_enc_cmpl_cb */
      log::warn("{} Security Collision. Security is not completed", address);
      return;
    }

    /* verify bond */
    if (get_security_client_interface().BTM_IsEncrypted(address, BT_TRANSPORT_LE)) {
      /* if link has been encrypted */
      OnEncryptionComplete(address, tBTM_STATUS::BTM_SUCCESS);
      return;
    }

    tBTM_STATUS result = get_security_client_interface().BTM_SetEncryption(
            address, BT_TRANSPORT_LE, nullptr, nullptr, BTM_BLE_SEC_ENCRYPT);

    log::info("Encryption required for {}. Request result: 0x{:02x}", address, result);

    if (result == tBTM_STATUS::BTM_ERR_KEY_MISSING) {
      log::error("Link key unknown for {}, disconnect profile", address);
      bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
              leAudioDevice->group_id_, address, ConnectionState::CONNECTED,
              bluetooth::le_audio::ConnectionStatus::FAILED_BTM_ERR_KEY_MISSING);

      /* If link cannot be enctypted, disconnect profile */
      BTA_GATTC_Close(conn_id);
    }
  }

  void RegisterKnownNotifications(LeAudioDevice* leAudioDevice, bool gatt_register,
                                  bool write_ccc) {
    log::info("device: {}", leAudioDevice->address_);

    if (leAudioDevice->ctp_hdls_.val_hdl == 0) {
      log::error("Control point characteristic is mandatory - disconnecting device {}",
                 leAudioDevice->address_);
      DisconnectDevice(leAudioDevice);
      return;
    }

    /* GATTC will omit not registered previously handles */
    for (auto pac_tuple : leAudioDevice->snk_pacs_) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 std::get<0>(pac_tuple), gatt_register, write_ccc);
    }
    for (auto pac_tuple : leAudioDevice->src_pacs_) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 std::get<0>(pac_tuple), gatt_register, write_ccc);
    }

    if (leAudioDevice->audio_locations_.sink) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 leAudioDevice->audio_locations_.sink->handles, gatt_register,
                                 write_ccc);
    }
    if (leAudioDevice->audio_locations_.source) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 leAudioDevice->audio_locations_.source->handles, gatt_register,
                                 write_ccc);
    }

    if (leAudioDevice->audio_avail_hdls_.val_hdl != 0) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 leAudioDevice->audio_avail_hdls_, gatt_register, write_ccc);
    }

    if (leAudioDevice->audio_supp_cont_hdls_.val_hdl != 0) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                                 leAudioDevice->audio_supp_cont_hdls_, gatt_register, write_ccc);
    }

    for (struct ase& ase : leAudioDevice->ases_) {
      subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_, ase.hdls,
                                 gatt_register, write_ccc);
    }

    subscribe_for_notification(leAudioDevice->conn_id_, leAudioDevice->address_,
                               leAudioDevice->ctp_hdls_, gatt_register, write_ccc);
  }

  void changeMtuIfPossible(LeAudioDevice* leAudioDevice) {
    if (leAudioDevice->mtu_ < kBapMinimumAttMtu) {
      log::info("Configure MTU");
      /* Use here kBapMinimumAttMtu, because we know that GATT will request
       * default ATT MTU anyways. We also know that GATT will use this
       * kBapMinimumAttMtu as an input for Data Length Update procedure in the controller.
       */
      BTA_GATTC_ConfigureMTU(leAudioDevice->conn_id_, kBapMinimumAttMtu);
    }
  }

  void ReadMustHaveAttributesOnReconnect(LeAudioDevice* leAudioDevice) {
    bool is_eatt_supported = gatt_profile_get_eatt_support_by_conn_id(leAudioDevice->conn_id_) &&
                             !btif_storage_is_gatt_multi_read_broken(leAudioDevice->address_);

    log::verbose("{}, eatt supported {}", leAudioDevice->address_, is_eatt_supported);
    /* Here we read
     * 1) ASCS Control Point CCC descriptor in order to validate proper
     *    behavior of remote device which should store CCC values for bonded device.
     * 2) Available Context Types which normally should be notified by the server,
     *    but since it is crucial for proper streaming experiance, and in the same time
     *    it can change very often which, as we observed, might lead to not being sent by
     *    remote devices
     */
    if (true || !is_eatt_supported) {
      BtaGattQueue::ReadCharacteristic(leAudioDevice->conn_id_,
                                       leAudioDevice->audio_avail_hdls_.val_hdl,
                                       OnGattReadRspStatic, nullptr);
      BtaGattQueue::ReadCharacteristic(leAudioDevice->conn_id_, leAudioDevice->ctp_hdls_.ccc_hdl,
                                       OnGattReadRspStatic, nullptr);
    } else {
      tBTA_GATTC_MULTI multi_read = {.num_attr = 2,
                                     .handles = {leAudioDevice->audio_avail_hdls_.val_hdl,
                                                 leAudioDevice->ctp_hdls_.ccc_hdl}};

      BtaGattQueue::ReadMultiCharacteristic(leAudioDevice->conn_id_, multi_read,
                                            OnGattReadMultiRspStatic, nullptr);
    }
  }

  void OnEncryptionComplete(const RawAddress& address, tBTM_STATUS status) {
    log::info("{} status {}", address, btm_status_text(status));
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (leAudioDevice == nullptr || (leAudioDevice->conn_id_ == GATT_INVALID_CONN_ID)) {
      log::warn("Skipping device which is {}",
                leAudioDevice ? " not connected by service." : " null");
      return;
    }

    if (status != tBTM_STATUS::BTM_SUCCESS) {
      log::error("Encryption failed status: {}", btm_status_text(status));
      if (leAudioDevice->GetConnectionState() ==
          DeviceConnectState::CONNECTED_BY_USER_GETTING_READY) {
        callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
        bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
                leAudioDevice->group_id_, address, ConnectionState::CONNECTED,
                bluetooth::le_audio::to_atom_btm_status(status));
      }

      leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTING);

      BTA_GATTC_Close(leAudioDevice->conn_id_);
      return;
    }

    if (leAudioDevice->encrypted_) {
      log::info("link already encrypted, nothing to do");
      return;
    }

    if (bluetooth::shim::GetController()->IsLeHdtSupported() &&
        get_btm_client_interface().peer.BTM_IsPhyHDTSupported(address, BT_TRANSPORT_LE)) {
      log::info("{} set preferred PHY to HDT", address);
      stack::leConnectionSetPhy(address, PHY_LE_HDT, PHY_LE_HDT, 0);
    } else if (bluetooth::shim::GetController()->SupportsBle2mPhy()) {
      log::info("{} set preferred PHY to 2M", address);
      stack::leConnectionSetPhy(address, PHY_LE_2M, PHY_LE_2M, 0);
    }

    changeMtuIfPossible(leAudioDevice);

    leAudioDevice->encrypted_ = true;

    /* If we know services, register for notifications */
    if (leAudioDevice->known_service_handles_and_capa_) {
      /* This registration will do subscribtion in local GATT as we
       * assume remote device keeps bonded CCC values.
       */
      RegisterKnownNotifications(leAudioDevice, true, false);
      ReadMustHaveAttributesOnReconnect(leAudioDevice);
    }

    /* If we know services and read is not ongoing, this is reconnection and
     * just notify connected  */
    if (leAudioDevice->known_service_handles_and_capa_ &&
        !leAudioDevice->notify_connected_after_read_) {
      log::info("Wait for CCC registration and MTU change request");
      return;
    }

    BTA_GATTC_ServiceSearchRequest(leAudioDevice->conn_id_);
  }

  void checkGroupConnectionStateAfterMemberDisconnect(int group_id) {
    /* This is fired t=kGroupConnectedWatchDelayMs after group member
     * got disconnected while either group members were connected.
     * We want to check here if there is any group member connected.
     * If so we should add other group members to allow list for better
     * reconnection experience. If  all group members are disconnected
     * i e.g. devices intentionally disconnected for other
     * purposes like pairing with other device, then we do nothing here and
     * device stay on the default reconnection policy (i.e. targeted
     * announcements)
     */
    auto group = aseGroups_.FindById(group_id);
    if (group == nullptr) {
      log::info("Group {} is destroyed.", group_id);
      return;
    }

    if (!group->IsAnyDeviceConnected() && !group->IsAnyDeviceGettingReady()) {
      log::info("No device ACL connected from group {}.", group_id);
      /* Make sure all devices are in the default BTM_BLE_BKG_CONNECT_TARGETED_ANNOUNCEMENTS */
      group->ApplyReconnectionMode(app_id_);
      return;
    }

    /* if group is still connected, make sure that other not connected
     * set members are in the allow list for the quick reconnect.
     * E.g. for the earbud case, probably one of the earbud is in the case now.
     */
    group->AddToAllowListNotConnectedGroupMembers(app_id_);
  }

  void scheduleGroupConnectedCheck(int group_id) {
    log::info("Schedule group_id {} connected check.", group_id);
    do_in_main_thread_delayed(
            base::BindOnce(&LeAudioClientImpl::checkGroupConnectionStateAfterMemberDisconnect,
                           weak_factory_.GetWeakPtr(), group_id),
            std::chrono::milliseconds(kGroupConnectedWatchDelayMs));
  }

  void autoConnect(RawAddress address) {
    auto leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (leAudioDevice == nullptr) {
      log::warn("Device {} not valid anymore", address);
      return;
    }

    BackgroundConnectIfNeeded(leAudioDevice);
  }

  void scheduleAutoConnect(RawAddress& address) {
    log::info("Schedule auto connect {}", address);
    do_in_main_thread_delayed(
            base::BindOnce(&LeAudioClientImpl::autoConnect, weak_factory_.GetWeakPtr(), address),
            std::chrono::milliseconds(kAutoConnectAfterOwnDisconnectDelayMs));
  }

  void recoveryReconnect(RawAddress address) {
    log::info("Reconnecting to {} after timeout on state machine.", address);
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);

    if (leAudioDevice == nullptr ||
        leAudioDevice->GetConnectionState() != DeviceConnectState::DISCONNECTING_AND_RECOVER) {
      log::warn("Device {}, not interested in recovery connect anymore", address);
      return;
    }

    auto group = GetGroupIfEnabled(leAudioDevice->group_id_);

    if (group != nullptr) {
      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTING_AUTOCONNECT);
      BTA_GATTC_Open(app_id_, address, BTM_BLE_DIRECT_CONNECTION);
    } else {
      leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);
    }
  }

  void scheduleRecoveryReconnect(RawAddress& address) {
    log::info("Schedule reconnecting to {} after timeout on state machine.", address);
    do_in_main_thread_delayed(base::BindOnce(&LeAudioClientImpl::recoveryReconnect,
                                             weak_factory_.GetWeakPtr(), address),
                              std::chrono::milliseconds(kRecoveryReconnectDelayMs));
  }

  void verifyIfValidCsisDevice(RawAddress address) {
    log::info("checking being a group member: {}", address);
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);

    if (leAudioDevice == nullptr) {
      log::warn("Device {}, probably removed", address);
      return;
    }

    if (leAudioDevice->group_id_ == bluetooth::groups::kGroupUnknown) {
      auto csis_instance = bluetooth::csis::CsisClient::Get();

      if (csis_instance && !csis_instance->ShallCsisBeUsedForTheDevice(leAudioDevice->address_)) {
        log::info("{} Not a CSIS member. Create group by our own", leAudioDevice->address_);
        DeviceGroups::Get()->AddDevice(leAudioDevice->address_,
                                       bluetooth::le_audio::uuid::kCapServiceUuid);
        return;
      }

      disconnectInvalidDevice(leAudioDevice, ", device not a valid group member",
                              LeAudioHealthDeviceStatType::INVALID_CSIS);
      return;
    }
  }

  /* This is called, when CSIS native module is about to add device to the
   * group once the CSIS service will be verified on the remote side.
   * After some time (kCsisGroupMemberDelayMs)  a verifyIfValidCsisDevice will be
   * called and will verify if the remote device has a group_id properly set.
   * if not, it means there is something wrong with CSIS service on the remote
   * side.
   */
  void scheduleGuardForCsisAdd(RawAddress& address) {
    log::info("Schedule reconnecting to {} after timeout on state machine.", address);
    do_in_main_thread_delayed(base::BindOnce(&LeAudioClientImpl::verifyIfValidCsisDevice,
                                             weak_factory_.GetWeakPtr(), address),
                              std::chrono::milliseconds(kCsisGroupMemberDelayMs));
  }

  void OnGattDisconnected(tCONN_ID conn_id, AppId /*app_id*/, RawAddress address,
                          tGATT_DISCONN_REASON reason) {
    log::info("OnGattDisconnected");
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);

    if (!leAudioDevice) {
      log::error(", skipping unknown leAudioDevice, address: {}", address);
      return;
    }

    leAudioDevice->acl_asymmetric_ = false;
    BtaGattQueue::Clean(leAudioDevice->conn_id_);
    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

    DeregisterNotifications(leAudioDevice);

    callbacks_->OnConnectionState(ConnectionState::DISCONNECTED, address);
    leAudioDevice->conn_id_ = GATT_INVALID_CONN_ID;
    leAudioDevice->mtu_ = 0;
    leAudioDevice->closing_stream_for_disconnection_ = false;
    leAudioDevice->encrypted_ = false;
    leAudioDevice->service_changed_proc_ = false;
    leAudioDevice->notify_connected_after_read_ = false;

    log::info("Remove service data, addr: {}", address);
    leAudioDevice->known_service_handles_and_capa_ = false;
    btif_storage_leaudio_clear_service_data(address);

    auto connection_state = leAudioDevice->GetConnectionState();

    leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTED);
    leAudioDevice->StopConnSubrate();

    groupStateMachine_->ProcessHciNotifAclDisconnected(group, leAudioDevice);

    bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
            leAudioDevice->group_id_, address, ConnectionState::DISCONNECTED,
            bluetooth::le_audio::ConnectionStatus::SUCCESS);

    if (connection_state == DeviceConnectState::REMOVING) {
      if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
        auto group = aseGroups_.FindById(leAudioDevice->group_id_);
        group_remove_node(group, address, true);
      }
      leAudioDevices_.Remove(address);
      return;
    }

    log::info("{}, autoconnect {}, reason 0x{:02x}, connection state {}", leAudioDevice->address_,
              leAudioDevice->autoconnect_flag_, reason,
              bluetooth::common::ToString(connection_state));

    if (connection_state == DeviceConnectState::DISCONNECTING_AND_RECOVER) {
      /* We are back after disconnecting device which was in a bad state.
       * lets try to reconnected - 30 sec with direct connect and later fallback
       * to default background reconnection mode.
       * Since GATT notifies us before ACL was dropped, let's wait a bit
       * before we do reconnect.
       *
       * Also, make sure that device has state which allows to do recover
       */
      leAudioDevice->SetConnectionState(DeviceConnectState::DISCONNECTING_AND_RECOVER);
      scheduleRecoveryReconnect(address);
      return;
    }

    /* Attempt background re-connect if disconnect was not initiated locally
     * or if autoconnect is set and device got disconnected because of some
     * issues
     */
    if (group == nullptr || !group->IsEnabled()) {
      log::error("Group id {} ({}) disabled or null", leAudioDevice->group_id_,
                 std::format_ptr(group));
      return;
    }

    if (reason == GATT_CONN_TERMINATE_LOCAL_HOST) {
      if (leAudioDevice->autoconnect_flag_) {
        /* In this case ACL might not yet been disconnected */
        scheduleAutoConnect(address);
      }
      return;
    }

    /* Remote disconnects from us or Timeout happens */
    /* In this case ACL is disconnected */
    if (reason == GATT_CONN_TIMEOUT) {
      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTING_AUTOCONNECT);

      /* If timeout try to reconnect for 30 sec.*/
      BTA_GATTC_Open(app_id_, address, BTM_BLE_DIRECT_CONNECTION);
      return;
    }

    /* In other disconnect reasons we act based on the autoconnect_flag_ */
    if (leAudioDevice->autoconnect_flag_) {
      if (group->IsAnyDeviceConnected() || group->IsAnyDeviceGettingReady()) {
        /* If any device in the set is still connected or getting ready, let's
         * give it some time before stack decides to put device into accept list
         * or start TA reconnection mode for the device.
         */
        scheduleGroupConnectedCheck(leAudioDevice->group_id_);
      } else {
        group->ApplyReconnectionMode(app_id_);
      }
    }
  }

  bool subscribe_for_notification(tCONN_ID conn_id, const RawAddress& address,
                                  const struct bluetooth::le_audio::types::hdl_pair& handle_pair,
                                  bool gatt_register = true, bool write_ccc = true) {
    std::vector<uint8_t> value(2);
    uint8_t* ptr = value.data();
    uint16_t handle = handle_pair.val_hdl;
    uint16_t ccc_handle = handle_pair.ccc_hdl;

    log::info("conn id {}, gatt_register: {}, write_ccc: {}", conn_id, gatt_register, write_ccc);
    if (gatt_register &&
        BTA_GATTC_RegisterForNotifications(app_id_, address, handle) != GATT_SUCCESS) {
      log::error("cannot register for notification: {}", static_cast<int>(handle));
      return false;
    }

    if (write_ccc == false) {
      log::verbose("CCC is not written to {} (0x{:04x}), handle 0x{:04x}", address, conn_id,
                   ccc_handle);
      return true;
    }

    UINT16_TO_STREAM(ptr, GATT_CHAR_CLIENT_CONFIG_NOTIFICATION);

    BtaGattQueue::WriteDescriptor(
            conn_id, ccc_handle, std::move(value), GATT_WRITE,
            [](tCONN_ID conn_id, tGATT_STATUS status, uint16_t handle, uint16_t /*len*/,
               const uint8_t* /*value*/, void* data) {
              if (instance) {
                instance->OnGattWriteCcc(conn_id, status, handle, data);
              }
            },
            nullptr);
    return true;
  }

  /* Find the handle for the client characteristics configuration of a given
   * characteristics.
   */
  uint16_t find_ccc_handle(const gatt::Characteristic& charac) {
    auto iter = std::find_if(charac.descriptors.begin(), charac.descriptors.end(),
                             [](const auto& desc) {
                               return desc.uuid == Uuid::From16Bit(GATT_UUID_CHAR_CLIENT_CONFIG);
                             });

    return iter == charac.descriptors.end() ? 0 : (*iter).handle;
  }

  void ClearDeviceInformationAndStartSearch(LeAudioDevice* leAudioDevice,
                                            bool search_request = true) {
    if (!leAudioDevice) {
      log::warn("leAudioDevice is null");
      return;
    }

    log::info("{}", leAudioDevice->address_);

    /* Clear device audio directions, so group diretions will be updated using new values.
     * Find group and clear directions, as changed service may mean that
     * capabilities are changed.
     */
    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      leAudioDevice->audio_directions_ = 0;
      LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);
      if (group == nullptr) {
        log::error("Unknown group for leAudioDevice {} ({})", leAudioDevice->address_,
                   std::format_ptr(leAudioDevice));
      } else {
        group->audio_directions_ = 0;
      }
    }

    if (leAudioDevice->known_service_handles_and_capa_ == false &&
        leAudioDevice->notify_connected_after_read_ == false) {
      log::debug("Database already invalidated");
      return;
    }

    leAudioDevice->known_service_handles_and_capa_ = false;
    leAudioDevice->notify_connected_after_read_ = false;
    BtaGattQueue::Clean(leAudioDevice->conn_id_);
    DeregisterNotifications(leAudioDevice);

    if (leAudioDevice->GetConnectionState() == DeviceConnectState::CONNECTED) {
      leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTED_BY_USER_GETTING_READY);
    }

    btif_storage_leaudio_clear_service_data(leAudioDevice->address_);
    if (search_request) {
      BTA_GATTC_ServiceSearchRequest(leAudioDevice->conn_id_);
    }
  }

  void OnServiceChangeEvent(const RawAddress& address) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice) {
      log::warn("Skipping unknown leAudioDevice {} ({})", address, std::format_ptr(leAudioDevice));
      return;
    }

    log::info(" {}", address);

    if (leAudioDevice->conn_id_ != GATT_INVALID_CONN_ID) {
      leAudioDevice->service_changed_proc_ = true;
      ClearDeviceInformationAndStartSearch(leAudioDevice, false /* search_request */);
      return;
    }

    /* If device is not connected, just clear the handle information and this
     * will trigger service search onGattConnected */
    leAudioDevice->known_service_handles_and_capa_ = false;
    btif_storage_leaudio_clear_service_data(address);
  }

  void OnMtuChanged(tCONN_ID conn_id, uint16_t mtu) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    if (!leAudioDevice) {
      log::debug("Unknown connectect id {}", conn_id);
      return;
    }

    /**
     * BAP 1.01. 3.6.1
     * ATT and EATT transport requirements
     * The Unicast Client shall support a minimum ATT_MTU of 64 octets for one
     * Unenhanced ATT bearer, or for at least one Enhanced ATT bearer if the
     * Unicast Client supports Enhanced ATT bearers.
     *
     */
    if (mtu < 64) {
      log::error("Device {} MTU is too low ({}). Disconnecting from LE Audio",
                 leAudioDevice->address_, mtu);
      Disconnect(leAudioDevice->address_);
      return;
    }

    leAudioDevice->mtu_ = mtu;
  }

  void OnPhyUpdate(tCONN_ID conn_id, uint8_t tx_phy, uint8_t rx_phy, tGATT_STATUS status) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    if (leAudioDevice == nullptr) {
      log::debug("Unknown conn_id {:#x}", conn_id);
      return;
    }

    log::info("{}, tx_phy: {:#x}, rx_phy: {:#x} , status: {:#x}", leAudioDevice->address_, tx_phy,
              rx_phy, status);
  }

  void OnConnParameterUpdate(uint16_t conn_id, tGATT_STATUS status) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    if (leAudioDevice == nullptr) {
      return;
    }

    leAudioDevice->OnConnParameterUpdate(status);
  }

  void OnSubrateChanged(uint16_t conn_id, tGATT_STATUS status) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    if (leAudioDevice == nullptr) {
      return;
    }

    leAudioDevice->OnSubrateChanged(status);
  }

  void OnGattServiceDiscoveryDone(const RawAddress& address) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(address);
    if (!leAudioDevice || (leAudioDevice->conn_id_ == GATT_INVALID_CONN_ID)) {
      log::verbose("skipping unknown leAudioDevice, address {} ({})", address,
                   std::format_ptr(leAudioDevice));
      return;
    }

    log::info("{}, service_changed_proc: {}", address, leAudioDevice->service_changed_proc_);

    if (!leAudioDevice->encrypted_) {
      log::debug("Wait for device to be encrypted");
      return;
    }

    if (leAudioDevice->service_changed_proc_) {
      leAudioDevice->service_changed_proc_ = false;
      BTA_GATTC_ServiceSearchRequest(leAudioDevice->conn_id_);
    }
  }

  void disconnectInvalidDevice(LeAudioDevice* leAudioDevice, std::string error_string,
                               LeAudioHealthDeviceStatType stat) {
    log::error("{}, {}", leAudioDevice->address_, error_string);
    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->AddStatisticForDevice(leAudioDevice, stat);
    }
    DisconnectDevice(leAudioDevice);
  }

  /* This method is called after connection beginning to identify and initialize
   * a le audio device. Any missing mandatory attribute will result in reverting
   * and cleaning up device.
   */
  void OnServiceSearchComplete(tCONN_ID conn_id, tGATT_STATUS status) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);

    if (!leAudioDevice) {
      log::error("skipping unknown leAudioDevice, conn_id: 0x{:x}", conn_id);
      return;
    }

    if (status != GATT_SUCCESS) {
      /* close connection and report service discovery complete with error */
      log::error("Service discovery failed");

      DisconnectDevice(leAudioDevice);
      return;
    }

    if (!leAudioDevice->encrypted_) {
      log::warn("Device not yet bonded - waiting for encryption");
      return;
    }

    if (leAudioDevice->known_service_handles_and_capa_ ||
        leAudioDevice->notify_connected_after_read_) {
      log::info("Services already known or discovered for {}, known: {}, read_scheduled: {}",
                leAudioDevice->address_, leAudioDevice->known_service_handles_and_capa_,
                leAudioDevice->notify_connected_after_read_);
      return;
    }

    const std::list<gatt::Service>* services = BTA_GATTC_GetServices(conn_id);

    const gatt::Service* pac_svc = nullptr;
    const gatt::Service* ase_svc = nullptr;
    const gatt::Service* tmas_svc = nullptr;
    const gatt::Service* gmap_svc = nullptr;

    std::vector<uint16_t> csis_primary_handles;
    uint16_t cas_csis_included_handle = 0;

    for (const gatt::Service& tmp : *services) {
      if (tmp.uuid == bluetooth::le_audio::uuid::kPublishedAudioCapabilityServiceUuid) {
        log::info("Found Published Audio Capability service, handle: 0x{:04x}, device: {}",
                  tmp.handle, leAudioDevice->address_);
        pac_svc = &tmp;
      } else if (tmp.uuid == bluetooth::le_audio::uuid::kAudioStreamControlServiceUuid) {
        log::info("Found Audio Stream Control service, handle: 0x{:04x}, device: {}", tmp.handle,
                  leAudioDevice->address_);
        ase_svc = &tmp;
      } else if (tmp.uuid == bluetooth::csis::kCsisServiceUuid) {
        log::info(
                "Found Coordinated Set Identification service, handle: 0x{:04x}, is primary: {}, "
                "device: {}",
                tmp.handle, tmp.is_primary, leAudioDevice->address_);
        if (tmp.is_primary) {
          csis_primary_handles.push_back(tmp.handle);
        }
      } else if (tmp.uuid == bluetooth::le_audio::uuid::kCapServiceUuid) {
        log::info("Found Common Audio service, handle: 0x{:04x}, device: {}", tmp.handle,
                  leAudioDevice->address_);

        /* Try to find context for CSIS instances */
        for (auto& included_srvc : tmp.included_services) {
          if (included_srvc.uuid == bluetooth::csis::kCsisServiceUuid) {
            log::info("CSIS included into CAS");
            if (bluetooth::csis::CsisClient::IsCsisClientRunning()) {
              cas_csis_included_handle = included_srvc.start_handle;
            }

            break;
          }
        }
      } else if (tmp.uuid == bluetooth::le_audio::uuid::kTelephonyMediaAudioServiceUuid) {
        log::info("Found Telephony and Media Audio service, handle: 0x{:04x}, device: {}",
                  tmp.handle, leAudioDevice->address_);
        tmas_svc = &tmp;
      } else if (tmp.uuid == bluetooth::le_audio::uuid::kGamingAudioServiceUuid) {
        log::info("Found Gaming Audio service, handle: 0x{:04x}, device: {}", tmp.handle,
                  leAudioDevice->address_);
        gmap_svc = &tmp;
      }
    }

    if (!pac_svc || !ase_svc) {
      disconnectInvalidDevice(leAudioDevice, "No mandatory le audio services found (pacs or ascs)",
                              LeAudioHealthDeviceStatType::INVALID_DB);
      return;
    }

    /* Refresh PACs handles */
    leAudioDevice->ClearPACs();

    for (const gatt::Characteristic& charac : pac_svc->characteristics) {
      if (charac.uuid ==
          bluetooth::le_audio::uuid::kSinkPublishedAudioCapabilityCharacteristicUuid) {
        struct hdl_pair hdl_pair;
        hdl_pair.val_hdl = charac.value_handle;
        hdl_pair.ccc_hdl = find_ccc_handle(charac);

        if (hdl_pair.ccc_hdl == 0) {
          log::info(", Sink PACs ccc not available");
        }

        if (hdl_pair.ccc_hdl != 0 &&
            !subscribe_for_notification(conn_id, leAudioDevice->address_, hdl_pair)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe for snk pac char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state of sink PACs */
        BtaGattQueue::ReadCharacteristic(conn_id, hdl_pair.val_hdl, OnGattReadRspStatic, nullptr);

        leAudioDevice->snk_pacs_.push_back(std::make_tuple(
                hdl_pair, std::vector<struct bluetooth::le_audio::types::acs_ac_record>()));

        log::info("Found Sink PAC characteristic, handle: 0x{:04x}, ccc handle: 0x{:04x}, addr: {}",
                  charac.value_handle, hdl_pair.ccc_hdl, leAudioDevice->address_);
      } else if (charac.uuid ==
                 bluetooth::le_audio::uuid::kSourcePublishedAudioCapabilityCharacteristicUuid) {
        struct hdl_pair hdl_pair;
        hdl_pair.val_hdl = charac.value_handle;
        hdl_pair.ccc_hdl = find_ccc_handle(charac);

        if (hdl_pair.ccc_hdl == 0) {
          log::info(", Source PACs ccc not available");
        }

        if (hdl_pair.ccc_hdl != 0 &&
            !subscribe_for_notification(conn_id, leAudioDevice->address_, hdl_pair)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe for src pac char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state of source PACs */
        BtaGattQueue::ReadCharacteristic(conn_id, hdl_pair.val_hdl, OnGattReadRspStatic, nullptr);

        leAudioDevice->src_pacs_.push_back(std::make_tuple(
                hdl_pair, std::vector<struct bluetooth::le_audio::types::acs_ac_record>()));

        log::info(
                "Found Source PAC characteristic, handle: 0x{:04x}, ccc handle: 0x{:04x}, addr: {}",
                charac.value_handle, hdl_pair.ccc_hdl, leAudioDevice->address_);
      } else if (charac.uuid == bluetooth::le_audio::uuid::kSinkAudioLocationCharacteristicUuid) {
        auto ccc_hdl = find_ccc_handle(charac);
        leAudioDevice->audio_locations_.sink.emplace(
                hdl_pair(charac.value_handle, ccc_hdl),
                AudioLocations(
                        bluetooth::le_audio::codec_spec_conf::kLeAudioLocationUninitialized));

        if (ccc_hdl == 0) {
          log::info(", snk audio locations char doesn't have ccc");
        } else if (!subscribe_for_notification(conn_id, leAudioDevice->address_,
                                               leAudioDevice->audio_locations_.sink->handles)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe for snk locations char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state of sink audio locations */
        BtaGattQueue::ReadCharacteristic(conn_id,
                                         leAudioDevice->audio_locations_.sink->handles.val_hdl,
                                         OnGattReadRspStatic, nullptr);

        log::info(
                "Found Sink audio locations characteristic, handle: 0x{:04x}, ccc handle: "
                "0x{:04x}, addr: {}",
                charac.value_handle, ccc_hdl, leAudioDevice->address_);
      } else if (charac.uuid == bluetooth::le_audio::uuid::kSourceAudioLocationCharacteristicUuid) {
        auto ccc_hdl = find_ccc_handle(charac);
        leAudioDevice->audio_locations_.source.emplace(
                hdl_pair(charac.value_handle, ccc_hdl),
                AudioLocations(
                        bluetooth::le_audio::codec_spec_conf::kLeAudioLocationUninitialized));

        if (ccc_hdl == 0) {
          log::info(", src audio locations char doesn't have ccc");
        } else if (!subscribe_for_notification(conn_id, leAudioDevice->address_,
                                               leAudioDevice->audio_locations_.source->handles)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe for src locations char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state of source audio locations */
        BtaGattQueue::ReadCharacteristic(conn_id,
                                         leAudioDevice->audio_locations_.source->handles.val_hdl,
                                         OnGattReadRspStatic, nullptr);

        log::info(
                "Found Source audio locations characteristic, handle: 0x{:04x}, ccc handle: "
                "0x{:04x}, addr: {}",
                charac.value_handle, ccc_hdl, leAudioDevice->address_);
      } else if (charac.uuid ==
                 bluetooth::le_audio::uuid::kAvailableAudioContextsCharacteristicUuid) {
        leAudioDevice->audio_avail_hdls_.val_hdl = charac.value_handle;
        leAudioDevice->audio_avail_hdls_.ccc_hdl = find_ccc_handle(charac);

        if (leAudioDevice->audio_avail_hdls_.ccc_hdl == 0) {
          disconnectInvalidDevice(leAudioDevice, ", audio avails char doesn't have ccc",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        if (!subscribe_for_notification(conn_id, leAudioDevice->address_,
                                        leAudioDevice->audio_avail_hdls_)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe for audio avails char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state */
        BtaGattQueue::ReadCharacteristic(conn_id, leAudioDevice->audio_avail_hdls_.val_hdl,
                                         OnGattReadRspStatic, nullptr);

        log::info(
                "Found Available Audio Contexts characteristic, handle: "
                "0x{:04x}, ccc handle: 0x{:04x}, addr: {}",
                charac.value_handle, leAudioDevice->audio_avail_hdls_.ccc_hdl,
                leAudioDevice->address_);
      } else if (charac.uuid ==
                 bluetooth::le_audio::uuid::kSupportedAudioContextsCharacteristicUuid) {
        leAudioDevice->audio_supp_cont_hdls_.val_hdl = charac.value_handle;
        leAudioDevice->audio_supp_cont_hdls_.ccc_hdl = find_ccc_handle(charac);

        if (leAudioDevice->audio_supp_cont_hdls_.ccc_hdl == 0) {
          log::info(", audio supported char doesn't have ccc");
        }

        if (leAudioDevice->audio_supp_cont_hdls_.ccc_hdl != 0 &&
            !subscribe_for_notification(conn_id, leAudioDevice->address_,
                                        leAudioDevice->audio_supp_cont_hdls_)) {
          disconnectInvalidDevice(leAudioDevice,
                                  ", could not subscribe for audio supported ctx char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        /* Obtain initial state */
        BtaGattQueue::ReadCharacteristic(conn_id, leAudioDevice->audio_supp_cont_hdls_.val_hdl,
                                         OnGattReadRspStatic, nullptr);

        log::info(
                "Found Supported Audio Contexts characteristic, handle: 0x{:04x}, "
                "ccc handle: 0x{:04x}, addr: {}",
                charac.value_handle, leAudioDevice->audio_supp_cont_hdls_.ccc_hdl,
                leAudioDevice->address_);
      }
    }

    /* Refresh ASE handles */
    leAudioDevice->ases_.clear();

    for (const gatt::Characteristic& charac : ase_svc->characteristics) {
      log::info("Found characteristic, uuid: {}", charac.uuid.ToString());
      if (charac.uuid == bluetooth::le_audio::uuid::kSinkAudioStreamEndpointUuid ||
          charac.uuid == bluetooth::le_audio::uuid::kSourceAudioStreamEndpointUuid) {
        uint16_t ccc_handle = find_ccc_handle(charac);
        if (ccc_handle == 0) {
          disconnectInvalidDevice(leAudioDevice, ", ASE char doesn't have ccc",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }
        struct bluetooth::le_audio::types::hdl_pair hdls(charac.value_handle, ccc_handle);
        if (!subscribe_for_notification(conn_id, leAudioDevice->address_, hdls)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe ASE char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        int direction = charac.uuid == bluetooth::le_audio::uuid::kSinkAudioStreamEndpointUuid
                                ? bluetooth::le_audio::types::kLeAudioDirectionSink
                                : bluetooth::le_audio::types::kLeAudioDirectionSource;

        leAudioDevice->ases_.emplace_back(charac.value_handle, ccc_handle, direction);

        log::info(
                "Found ASE characteristic, handle: 0x{:04x}, ccc handle: 0x{:04x}, "
                "direction: {}, addr: {}",
                charac.value_handle, ccc_handle, direction, leAudioDevice->address_);
      } else if (charac.uuid ==
                 bluetooth::le_audio::uuid::kAudioStreamEndpointControlPointCharacteristicUuid) {
        leAudioDevice->ctp_hdls_.val_hdl = charac.value_handle;
        leAudioDevice->ctp_hdls_.ccc_hdl = find_ccc_handle(charac);

        if (leAudioDevice->ctp_hdls_.ccc_hdl == 0) {
          disconnectInvalidDevice(leAudioDevice, ", ASE ctp doesn't have ccc",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        if (!subscribe_for_notification(conn_id, leAudioDevice->address_,
                                        leAudioDevice->ctp_hdls_)) {
          disconnectInvalidDevice(leAudioDevice, ", could not subscribe ASE char",
                                  LeAudioHealthDeviceStatType::INVALID_DB);
          return;
        }

        log::info(
                "Found ASE Control Point characteristic, handle: 0x{:04x}, ccc "
                "handle: 0x{:04x}, addr: {}",
                charac.value_handle, leAudioDevice->ctp_hdls_.ccc_hdl, leAudioDevice->address_);
      } else if (com_android_bluetooth_flags_leaudio_fast_enable_support() &&
                 charac.uuid == bluetooth::le_audio::uuid::kAudioStreamEndpointFeatures) {
        leAudioDevice->ascs_feature_hdls_.val_hdl = charac.value_handle;
        leAudioDevice->ascs_feature_hdls_.ccc_hdl = find_ccc_handle(charac);
        log::info(
                "Found ASE features characteristic, handle: 0x{:04x}, ccc handle: 0x{:04x}, addr: "
                "{}",
                leAudioDevice->ascs_feature_hdls_.val_hdl,
                leAudioDevice->ascs_feature_hdls_.ccc_hdl, leAudioDevice->address_);
        BtaGattQueue::ReadCharacteristic(conn_id, leAudioDevice->ascs_feature_hdls_.val_hdl,
                                         OnGattReadRspStatic, nullptr);
        if (leAudioDevice->ascs_feature_hdls_.ccc_hdl != 0) {
          subscribe_for_notification(conn_id, leAudioDevice->address_,
                                     leAudioDevice->ascs_feature_hdls_);
        }
      }
    }

    if (tmas_svc) {
      for (const gatt::Characteristic& charac : tmas_svc->characteristics) {
        if (charac.uuid ==
            bluetooth::le_audio::uuid::kTelephonyMediaAudioProfileRoleCharacteristicUuid) {
          leAudioDevice->tmap_role_hdl_ = charac.value_handle;

          /* Obtain initial state of TMAP role */
          BtaGattQueue::ReadCharacteristic(conn_id, leAudioDevice->tmap_role_hdl_,
                                           OnGattReadRspStatic, nullptr);

          log::info(
                  "Found Telephony and Media Profile Role characteristic, handle: 0x{:04x}, "
                  "device: {}",
                  leAudioDevice->tmap_role_hdl_, leAudioDevice->address_);
        }
      }
    }

    if (gmap_svc) {
      leAudioDevice->gmap_client_ = std::make_unique<GmapClient>(leAudioDevice->address_);
      log::info("Found Gmap service, device: {}", leAudioDevice->address_);
      for (const gatt::Characteristic& charac : gmap_svc->characteristics) {
        if (charac.uuid == bluetooth::le_audio::uuid::kRoleCharacteristicUuid) {
          uint16_t handle = charac.value_handle;
          leAudioDevice->gmap_client_->setRoleHandle(handle);
          BtaGattQueue::ReadCharacteristic(conn_id, handle, OnGattReadRspStatic, nullptr);
          log::info("Found Gmap Role characteristic, handle: 0x{:04x}, device: {}",
                    leAudioDevice->gmap_client_->getRoleHandle(), leAudioDevice->address_);
        }
        if (charac.uuid == bluetooth::le_audio::uuid::kUnicastGameTerminalCharacteristicUuid) {
          uint16_t handle = charac.value_handle;
          leAudioDevice->gmap_client_->setUGTFeatureHandle(handle);
          BtaGattQueue::ReadCharacteristic(conn_id, handle, OnGattReadRspStatic, nullptr);
          log::info("Found Gmap UGT Feature characteristic, handle: 0x{:04x}, device: {}",
                    leAudioDevice->gmap_client_->getUGTFeatureHandle(), leAudioDevice->address_);
        }
      }

      // Store at least the handles
      btif_storage_leaudio_update_gmap_bin(leAudioDevice->address_);
    }

    leAudioDevice->notify_connected_after_read_ = true;
    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->AddStatisticForDevice(leAudioDevice,
                                                  LeAudioHealthDeviceStatType::VALID_DB);
    }

    /* If already known group id */
    if (leAudioDevice->group_id_ != bluetooth::groups::kGroupUnknown) {
      AseInitialStateReadRequest(leAudioDevice);
      return;
    }

    /* If device does not belong to any group yet we either add it to the
     * group by our self now or wait for Csis to do it. In both cases, let's
     * check if group is already assigned.
     */
    int group_id = DeviceGroups::Get()->GetGroupId(leAudioDevice->address_,
                                                   bluetooth::le_audio::uuid::kCapServiceUuid);
    if (group_id != bluetooth::groups::kGroupUnknown) {
      instance->group_add_node(group_id, leAudioDevice->address_);
      return;
    }

    /* Check if CAS includes primary CSIS service and use it for adding to the group if present*/
    if (!csis_primary_handles.empty() && cas_csis_included_handle) {
      auto iter = std::find(csis_primary_handles.begin(), csis_primary_handles.end(),
                            cas_csis_included_handle);
      if (iter != csis_primary_handles.end()) {
        log::info("{},  waiting for CSIS to create group for device", leAudioDevice->address_);
        scheduleGuardForCsisAdd(leAudioDevice->address_);
        return;
      }
    }

    log::info("{} Not a CSIS member. Create group by our own", leAudioDevice->address_);

    /* If there is no Csis just add device by our own */
    DeviceGroups::Get()->AddDevice(leAudioDevice->address_,
                                   bluetooth::le_audio::uuid::kCapServiceUuid);
  }

  void OnGattWriteCcc(tCONN_ID conn_id, tGATT_STATUS status, uint16_t hdl, void* /*data*/) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByConnId(conn_id);
    std::vector<struct ase>::iterator ase_it;

    if (!leAudioDevice) {
      log::error("unknown conn_id=0x{:x}", conn_id);
      return;
    }

    if (status == GATT_DATABASE_OUT_OF_SYNC) {
      log::info("Database out of sync for {}, conn_id: 0x{:04x}", leAudioDevice->address_, conn_id);
      ClearDeviceInformationAndStartSearch(leAudioDevice);
      return;
    }

    if (status == GATT_SUCCESS) {
      log::info("Successfully registered on ccc: 0x{:04x}, device: {}", hdl,
                leAudioDevice->address_);

      if (leAudioDevice->ctp_hdls_.ccc_hdl == hdl &&
          leAudioDevice->known_service_handles_and_capa_ &&
          !leAudioDevice->notify_connected_after_read_) {
        /* Reconnection case. Control point is the last CCC LeAudio is
         * registering for on reconnection */
        connectionReady(leAudioDevice);
      }

      return;
    }

    log::error("Failed to register for notifications: 0x{:04x}, device: {}, status: 0x{:02x}", hdl,
               leAudioDevice->address_, status);

    ase_it =
            std::find_if(leAudioDevice->ases_.begin(), leAudioDevice->ases_.end(),
                         [&hdl](const struct ase& ase) -> bool { return ase.hdls.ccc_hdl == hdl; });

    if (ase_it == leAudioDevice->ases_.end()) {
      log::error("Unknown ccc handle: 0x{:04x}, device: {}", hdl, leAudioDevice->address_);
      return;
    }

    BTA_GATTC_DeregisterForNotifications(app_id_, leAudioDevice->address_, ase_it->hdls.val_hdl);
  }

  void AttachToStreamingGroupIfNeeded(LeAudioDevice* leAudioDevice) {
    if (leAudioDevice->group_id_ != active_group_id_) {
      log::info("group  {} is not streaming. Nothing to do", leAudioDevice->group_id_);
      return;
    }

    if (leAudioDevice->GetConnectionState() != DeviceConnectState::CONNECTED) {
      /* Do nothing, wait until device is connected */
      log::debug("{} is not yet connected", leAudioDevice->address_);
      return;
    }

    if (leAudioDevice->HaveActiveAse()) {
      log::debug("{} is already configured, nothing to do", leAudioDevice->address_);
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);

    auto group_metadata_contexts = get_bidirectional(group->GetMetadataContexts());
    auto device_available_contexts = leAudioDevice->GetAvailableContexts();
    if (!group_metadata_contexts.test_any(device_available_contexts)) {
      log::info(
              "{} does not have required context type. Group Context type: {}, device available {}",
              leAudioDevice->address_, common::ToString(group_metadata_contexts),
              common::ToString(device_available_contexts));
      return;
    }

    /* Restore configuration */
    auto* stream_conf = &group->stream_conf;

    if (audio_sender_state_ == AudioState::IDLE && audio_receiver_state_ == AudioState::IDLE) {
      log::debug("Device not streaming but active - nothing to do");
      return;
    }

    if (!stream_conf->conf) {
      log::info("Configuration not yet set. Nothing to do now");
      return;
    }

    log::info("Attaching {} to group: {}", leAudioDevice->address_, leAudioDevice->group_id_);

    for (auto direction : {bluetooth::le_audio::types::kLeAudioDirectionSink,
                           bluetooth::le_audio::types::kLeAudioDirectionSource}) {
      log::info("Looking for requirements: {} - {}", stream_conf->conf->name,
                direction == 1 ? "snk" : "src");
      const auto& pacs = (direction == bluetooth::le_audio::types::kLeAudioDirectionSink)
                                 ? leAudioDevice->snk_pacs_
                                 : leAudioDevice->src_pacs_;
      for (const auto& ent : stream_conf->conf->confs.get(direction)) {
        if (!bluetooth::le_audio::utils::GetConfigurationSupportedPac(
                    pacs, ent.codec, ent.vendor_metadata, configuration_context_type_)) {
          log::info("Configuration is not supported by device {}", leAudioDevice->address_);

          /* Reconfigure if newly connected member device cannot support
           * current codec configuration */
          initReconfiguration(group, configuration_context_type_);
          return;
        }
      }
    }

    /* Do not put the TBS CCID when not using Telecom for the VoIP calls. */
    auto ccid_contexts = group->GetMetadataContexts();
    if (IsInVoipCall() && !IsInCall()) {
      ccid_contexts.sink.unset(LeAudioContextType::CONVERSATIONAL);
      ccid_contexts.source.unset(LeAudioContextType::CONVERSATIONAL);
    }
    BidirectionalPair<std::vector<uint8_t>> ccids = {
            .sink = ContentControlIdKeeper::GetInstance()->GetAllCcids(ccid_contexts.sink),
            .source = ContentControlIdKeeper::GetInstance()->GetAllCcids(ccid_contexts.source)};

    if (!groupStateMachine_->AttachToStream(group, leAudioDevice, std::move(ccids))) {
      log::warn("Could not add device {} to the group {} streaming.", leAudioDevice->address_,
                group->group_id_);
      scheduleAttachDeviceToTheStream(leAudioDevice->address_);
    } else {
      speed_start_setup(group->group_id_, configuration_context_type_, 1);
    }
  }

  void restartAttachToTheStream(const RawAddress& addr) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByAddress(addr);
    if (leAudioDevice == nullptr || leAudioDevice->conn_id_ == GATT_INVALID_CONN_ID) {
      log::info("Device {} not available anymore", addr);
      return;
    }
    AttachToStreamingGroupIfNeeded(leAudioDevice);
  }

  void scheduleAttachDeviceToTheStream(const RawAddress& addr) {
    log::info("Device {} is scheduled for streaming", addr);
    do_in_main_thread_delayed(base::BindOnce(&LeAudioClientImpl::restartAttachToTheStream,
                                             weak_factory_.GetWeakPtr(), addr),
                              std::chrono::milliseconds(kDeviceAttachDelayMs));
  }

  void SendAudioGroupSelectableCodecConfigChanged(LeAudioDeviceGroup* group) {
    auto leAudioDevice = group->GetFirstDevice();
    callbacks_->OnAudioGroupSelectableCodecConf(
            group->group_id_,
            CodecManager::GetInstance()->GetRemoteAudioCodecCapa(leAudioDevice->src_pacs_),
            CodecManager::GetInstance()->GetRemoteAudioCodecCapa(leAudioDevice->snk_pacs_));
  }

  void SendAudioGroupCurrentCodecConfigChanged(LeAudioDeviceGroup* group) {
    if (group == nullptr) {
      log::warn("group is nullptr skip update");
      return;
    }
    // This shall be called when configuration changes
    log::debug("{}", group->group_id_);

    auto audio_set_conf = group->GetConfiguration(configuration_context_type_);
    if (!audio_set_conf) {
      log::warn("Stream configuration is not valid for group id {}", group->group_id_);
      return;
    }

    /* Send the initial codec info to the BT Audio HAL before it even resumes and CISes are created
     * Note: This will allow the BT Audio HAL to prepare to the appriopriate coding offloading.
     */
    CodecManager::GetInstance()->UpdateSelectedCodecConfig(*audio_set_conf);

    bluetooth::le_audio::btle_audio_codec_config_t input_config{};
    bluetooth::le_audio::utils::fillStreamParamsToBtLeAudioCodecConfig(audio_set_conf->confs.source,
                                                                       input_config);

    bluetooth::le_audio::btle_audio_codec_config_t output_config{};
    bluetooth::le_audio::utils::fillStreamParamsToBtLeAudioCodecConfig(audio_set_conf->confs.sink,
                                                                       output_config);

    callbacks_->OnAudioGroupCurrentCodecConf(group->group_id_, input_config, output_config);
  }

  void SendAudioGroupContextCodecConfigChanged(LeAudioDeviceGroup* group,
            LeAudioContextType context_type) {
    // This shall be called when configuration changes for context
    log::debug("group_id {}", group->group_id_);

    auto audio_set_conf = group->GetConfiguration(context_type);
    if (!audio_set_conf) {
      log::warn("Stream configuration is not valid for group id {}", group->group_id_);
      return;
    }

    bluetooth::le_audio::btle_audio_codec_config_t input_config{};
    bluetooth::le_audio::utils::fillStreamParamsToBtLeAudioCodecConfig(audio_set_conf->confs.source,
                                                                        input_config);

    bluetooth::le_audio::btle_audio_codec_config_t output_config{};
    bluetooth::le_audio::utils::fillStreamParamsToBtLeAudioCodecConfig(audio_set_conf->confs.sink,
                                                                        output_config);

    callbacks_->OnAudioGroupCurrentCodecConf(group->group_id_, input_config, output_config);
  }

  void verifyPossibleMonoLocations(LeAudioDevice* leAudioDevice) {
    auto mono_location =
            AudioLocations(bluetooth::le_audio::codec_spec_conf::kLeAudioLocationMonoAudio);
    if (!leAudioDevice->audio_locations_.sink) {
      if (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSink) > 0) {
        log::info("{}, Mono sink location", leAudioDevice->address_);
        leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSink;
        leAudioDevice->audio_locations_.sink.emplace(hdl_pair(0, 0), mono_location);
        callbacks_->OnSinkAudioLocationAvailable(leAudioDevice->address_, mono_location);
      }
    }

    if (!leAudioDevice->audio_locations_.source) {
      if (leAudioDevice->GetAseCount(bluetooth::le_audio::types::kLeAudioDirectionSource) > 0) {
        log::info("{}, Mono source location", leAudioDevice->address_);
        leAudioDevice->audio_directions_ |= bluetooth::le_audio::types::kLeAudioDirectionSource;
        leAudioDevice->audio_locations_.source.emplace(hdl_pair(0, 0), mono_location);
      }
    }
  }
  void connectionReady(LeAudioDevice* leAudioDevice) {
    log::debug("{},  {}", leAudioDevice->address_,
               bluetooth::common::ToString(leAudioDevice->GetConnectionState()));

    auto connection_state = leAudioDevice->GetConnectionState();

    if (connection_state != DeviceConnectState::CONNECTED_BY_USER_GETTING_READY &&
        connection_state != DeviceConnectState::CONNECTED_AUTOCONNECT_GETTING_READY) {
      log::warn(
              "{} connectionReady() called while in state {} "
              "- ignoring stale GATT discovery completion",
              leAudioDevice->address_, bluetooth::common::ToString(connection_state));
      return;
    }

    /* In this point if either autoconnect_flag_ is false or known_service_handles_and_capa_ is
     * false, it means there is a need to update a storage and move those two flags to true. This is
     * because whenever this function is called it means profile is connected and autoconnect shall
     * apply. Note that autoconnect is disabled when profile is disabled.
     */
    bool update_storage = false;

    if (!leAudioDevice->known_service_handles_and_capa_) {
      update_storage = true;
      leAudioDevice->known_service_handles_and_capa_ = true;
    }

    if (leAudioDevice->autoconnect_flag_ == false) {
      update_storage = true;
      leAudioDevice->autoconnect_flag_ = true;
    }

    if (update_storage) {
      btif_storage_set_leaudio_autoconnect(leAudioDevice->address_, true);
    }

    verifyPossibleMonoLocations(leAudioDevice);

    leAudioDevice->SetConnectionState(DeviceConnectState::CONNECTED);
    bluetooth::le_audio::MetricsCollector::Get()->OnConnectionStateChanged(
            leAudioDevice->group_id_, leAudioDevice->address_, ConnectionState::CONNECTED,
            bluetooth::le_audio::ConnectionStatus::SUCCESS);

    if (leAudioDevice->group_id_ == bluetooth::groups::kGroupUnknown) {
      log::warn("LeAudio device {} connected with no group", leAudioDevice->address_);
      callbacks_->OnConnectionState(ConnectionState::CONNECTED, leAudioDevice->address_);
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);
    if (group) {
      if (leAudioDevice->group_id_ == active_group_id_) {
        group->StartConnSubrateIfNeeded();
      }
      UpdateLocationsAndContextsAvailability(group, true);
    }

    /* Notify connected after contexts are notified */
    callbacks_->OnConnectionState(ConnectionState::CONNECTED, leAudioDevice->address_);

    AttachToStreamingGroupIfNeeded(leAudioDevice);

    /* Add other devices to allow list if there are any not yet connected
     * from the group
     */
    group->AddToAllowListNotConnectedGroupMembers(app_id_);
  }

  bool IsAseAcceptingAudioData(struct ase* ase) {
    if (ase == nullptr) {
      return false;
    }
    if (ase->state != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      return false;
    }
    if (ase->data_path_state != DataPathState::CONFIGURED) {
      return false;
    }

    return true;
  }

  enum ContentType {
    CONTENT_TYPE_UNINITIALIZED = 0x0000,
    CONTENT_TYPE_UNSPECIFIED = 0x0001,
    CONTENT_TYPE_CONVERSATIONAL = 0x0002,
    CONTENT_TYPE_MEDIA = 0x0004,
    CONTENT_TYPE_GAME = 0x0008,
    CONTENT_TYPE_INSTRUCTIONAL = 0x0010,
    CONTENT_TYPE_VOICEASSISTANTS = 0x0020,
    CONTENT_TYPE_LIVE = 0x0040,
    CONTENT_TYPE_SOUNDEFFECTS = 0x0080,
    CONTENT_TYPE_NOTIFICATIONS = 0x0100,
    CONTENT_TYPE_RINGTONE = 0x0200,
    CONTENT_TYPE_ALERTS = 0x0400,
    CONTENT_TYPE_EMERGENCYALARM = 0x0800,
    CONTENT_TYPE_RFU = 0x1000,
  };

  uint16_t LeAudioContextToIntContent(LeAudioContextType context_type) {
    switch (context_type) {
      case LeAudioContextType::MEDIA:
        return CONTENT_TYPE_MEDIA;
      case LeAudioContextType::GAME:
        return CONTENT_TYPE_GAME;
      case LeAudioContextType::CONVERSATIONAL:
        return CONTENT_TYPE_CONVERSATIONAL;
      case LeAudioContextType::LIVE:
        return CONTENT_TYPE_LIVE;
      case LeAudioContextType::RINGTONE:
        return CONTENT_TYPE_RINGTONE;
      case LeAudioContextType::VOICEASSISTANTS:
        return CONTENT_TYPE_VOICEASSISTANTS;
      case LeAudioContextType::INSTRUCTIONAL:
        return CONTENT_TYPE_INSTRUCTIONAL;
      case LeAudioContextType::SOUNDEFFECTS:
        return CONTENT_TYPE_SOUNDEFFECTS;
      case LeAudioContextType::NOTIFICATIONS:
        return CONTENT_TYPE_NOTIFICATIONS;
      case LeAudioContextType::ALERTS:
        return CONTENT_TYPE_ALERTS;
      case LeAudioContextType::EMERGENCYALARM:
        return CONTENT_TYPE_EMERGENCYALARM;
      default:
        return CONTENT_TYPE_UNSPECIFIED;
        break;
    }
    return 0;
  }

  // mix stero signal into mono
  std::vector<uint8_t> mono_blend(const std::vector<uint8_t>& buf, int bytes_per_sample,
                                  size_t frames) {
    std::vector<uint8_t> mono_out;
    mono_out.resize(frames * bytes_per_sample);

    if (bytes_per_sample == 2) {
      int16_t* out = (int16_t*)mono_out.data();
      const int16_t* in = (int16_t*)(buf.data());
      for (size_t i = 0; i < frames; ++i) {
        int accum = 0;
        accum += *in++;
        accum += *in++;
        accum /= 2;  // round to 0
        *out++ = accum;
      }
    } else if (bytes_per_sample == 4) {
      int32_t* out = (int32_t*)mono_out.data();
      const int32_t* in = (int32_t*)(buf.data());
      for (size_t i = 0; i < frames; ++i) {
        int accum = 0;
        accum += *in++;
        accum += *in++;
        accum /= 2;  // round to 0
        *out++ = accum;
      }
    } else {
      log::error("Don't know how to mono blend that {}!", bytes_per_sample);
    }
    return mono_out;
  }

  void PrepareAndSendToTwoCises(
          const std::vector<uint8_t>& data,
          const struct bluetooth::le_audio::stream_parameters& stream_params) {
    uint16_t left_cis_handle = 0;
    uint16_t right_cis_handle = 0;

    if (!sw_enc_left || !sw_enc_right) {
      log::error("Stereo encoder is null (left missing: {}, right missing: {}), skipping.",
                 sw_enc_left == nullptr, sw_enc_right == nullptr);
      return;
    }
    uint16_t number_of_required_samples_per_channel = sw_enc_left->GetNumOfSamplesPerChannel();
    uint8_t bytes_per_sample = sw_enc_left->GetNumOfBytesPerSample();
    if (data.size() <
        bytes_per_sample * 2 /* channels */ * number_of_required_samples_per_channel) {
      log::error("Missing samples. Data size: {} expected: {}", data.size(),
                 bytes_per_sample * 2 * number_of_required_samples_per_channel);
      return;
    }

    for (auto const& info : stream_params.stream_config.stream_map) {
      if (info.audio_channel_allocation &
          bluetooth::le_audio::codec_spec_conf::kLeAudioLocationAnyLeft) {
        left_cis_handle = info.stream_handle;
      }
      if (info.audio_channel_allocation &
          bluetooth::le_audio::codec_spec_conf::kLeAudioLocationAnyRight) {
        right_cis_handle = info.stream_handle;
      }
    }

    if (stream_params.stream_config.codec_frames_blocks_per_sdu != 1) {
      log::error("Codec Frame Blocks of {} is not supported by the software encoding",
                 +stream_params.stream_config.codec_frames_blocks_per_sdu);
    }

    uint16_t byte_count = stream_params.stream_config.octets_per_codec_frame;
    bool mix_to_mono = (left_cis_handle == 0) || (right_cis_handle == 0);
    if (mix_to_mono) {
      std::vector<uint8_t> mono =
              mono_blend(data, bytes_per_sample, number_of_required_samples_per_channel);
      if (left_cis_handle) {
        sw_enc_left->Encode(mono.data(), 1, byte_count);
      }

      if (right_cis_handle) {
        sw_enc_left->Encode(mono.data(), 1, byte_count);
      }
    } else {
      sw_enc_left->Encode(data.data(), 2, byte_count);
      sw_enc_right->Encode(data.data() + bytes_per_sample, 2, byte_count);
    }

    log::debug("left_cis_handle: {} right_cis_handle: {}", left_cis_handle, right_cis_handle);
    /* Send data to the controller */
    if (left_cis_handle) {
      IsoManager::GetInstance()->SendIsoData(
              left_cis_handle, (const uint8_t*)sw_enc_left->GetOutputBuffer().data(), byte_count);
    }

    if (right_cis_handle) {
      IsoManager::GetInstance()->SendIsoData(
              right_cis_handle, (const uint8_t*)sw_enc_right->GetOutputBuffer().data(), byte_count);
    }
  }

  void PrepareAndSendToSingleCis(
          const std::vector<uint8_t>& data,
          const struct bluetooth::le_audio::stream_parameters& stream_params) {
    uint16_t num_channels = stream_params.num_of_channels;
    uint16_t cis_handle = stream_params.stream_config.stream_map.front().stream_handle;

    if (!sw_enc_left || !sw_enc_right) {
      log::error("Encoder is null, skipping.");
      return;
    }
    uint16_t number_of_required_samples_per_channel = sw_enc_left->GetNumOfSamplesPerChannel();
    uint8_t bytes_per_sample = sw_enc_left->GetNumOfBytesPerSample();
    if ((int)data.size() <
        (bytes_per_sample * num_channels * number_of_required_samples_per_channel)) {
      log::error("Missing samples");
      return;
    }

    if (stream_params.stream_config.codec_frames_blocks_per_sdu != 1) {
      log::error("Codec Frame Blocks of {} is not supported by the software encoding",
                 +stream_params.stream_config.codec_frames_blocks_per_sdu);
    }

    uint16_t byte_count = stream_params.stream_config.octets_per_codec_frame;
    bool mix_to_mono = (num_channels == 1);
    if (mix_to_mono) {
      /* Since we always get two channels from framework, lets make it mono here
       */
      std::vector<uint8_t> mono =
              mono_blend(data, bytes_per_sample, number_of_required_samples_per_channel);
      sw_enc_left->Encode(mono.data(), 1, byte_count);
    } else {
      sw_enc_left->Encode((const uint8_t*)data.data(), 2, byte_count);
      // Output to the left channel buffer with `byte_count` offset
      sw_enc_right->Encode((const uint8_t*)data.data() + 2, 2, byte_count,
                           &sw_enc_left->GetOutputBuffer(), byte_count);
    }

    IsoManager::GetInstance()->SendIsoData(cis_handle,
                                           (const uint8_t*)sw_enc_left->GetOutputBuffer().data(),
                                           byte_count * num_channels);
  }

  const struct bluetooth::le_audio::stream_configuration* GetStreamSinkConfiguration(
          LeAudioDeviceGroup* group) {
    const struct bluetooth::le_audio::stream_configuration* stream_conf = &group->stream_conf;
    log::info("group_id: {}", group->group_id_);
    if (stream_conf->stream_params.sink.stream_config.stream_map.size() == 0) {
      return nullptr;
    }

    log::info("configuration: {}", stream_conf->conf->name);
    return stream_conf;
  }

  void ApplyPendingUpdate(LeAudioDeviceGroup* group) {
    bool target_reached = false;

    if (group->GetCurrentActiveSdu().sink > 0) {
      target_reached = IsoUpdatePolicy::IsAbrSduUpdateAllowed(*group);
    } else {
      target_reached = IsoUpdatePolicy::IsTargetUpdatePacketSequenceNumberReached(*group);
    }

    if (!target_reached || group->GetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      return;
    }

    if (group->GetCurrentActiveSdu().sink > 0) {
      log::info("Apply ABR config.");
    } else {
      log::info("Target update packet sequence number: {} reached. Updating config.",
                group->GetTargetUpdatePacketSequenceNumber());
    }
    group->SetTargetUpdatePacketSequenceNumber(kUpdatePacketSequenceNumberUninitialized);
    groupStateMachine_->UpdateStreamConfiguration(group);
    startSendingAudioWrapper(group);
  }

  bool ShouldInterceptAudioForIpu(LeAudioDeviceGroup* group) {
    if (audio_sender_state_ != AudioState::ISO_PARAMETER_UPDATE_TRANSITION) {
      return false;
    }

    log::debug("OnAudioDataReady: IPU transition - sending dummy");
    for (auto const& info : group->stream_conf.stream_params.sink.stream_config.stream_map) {
      IsoManager::GetInstance()->SendIsoData(info.stream_handle, nullptr, 0);
    }
    return true;
  }

  void OnAudioDataReady(const std::vector<uint8_t>& data) {
    if ((active_group_id_ == bluetooth::groups::kGroupUnknown) ||
        (audio_sender_state_ != AudioState::STARTED &&
         audio_sender_state_ != AudioState::ISO_PARAMETER_UPDATE_TRANSITION)) {
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("There is no streaming group available");
      return;
    }

    if (audio_sender_state_ == AudioState::ISO_PARAMETER_UPDATE_TRANSITION &&
        group->GetTargetUpdatePacketSequenceNumber() != kUpdatePacketSequenceNumberUninitialized) {
      ApplyPendingUpdate(group);
    }

    if (ShouldInterceptAudioForIpu(group)) {
      return;
    }

    auto stream_conf = group->stream_conf;

    if ((stream_conf.stream_params.sink.num_of_devices > 2) ||
        (stream_conf.stream_params.sink.num_of_devices == 0) ||
        stream_conf.stream_params.sink.stream_config.stream_map.empty()) {
      log::error("Stream configuration is not valid.");
      return;
    }

    if ((stream_conf.stream_params.sink.num_of_devices == 2) ||
        (stream_conf.stream_params.sink.stream_config.stream_map.size() == 2)) {
      /* Streaming to two devices or one device with 2 CISes */
      PrepareAndSendToTwoCises(data, stream_conf.stream_params.sink);
    } else {
      /* Streaming to one device and 1 CIS */
      PrepareAndSendToSingleCis(data, stream_conf.stream_params.sink);
    }
  }

  void CleanCachedMicrophoneData() {
    cached_channel_timestamp_ = 0;
    cached_channel_ = nullptr;
  }

  /* Handles audio data packets coming from the controller */
  void HandleIncomingCisData(uint8_t* data, uint16_t size, uint16_t cis_conn_hdl,
                             uint32_t timestamp) {
    /* Get only one channel for MONO microphone */
    /* Gather data for channel */
    if ((active_group_id_ == bluetooth::groups::kGroupUnknown) ||
        (audio_receiver_state_ != AudioState::STARTED)) {
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("There is no streaming group available");
      return;
    }

    uint16_t left_cis_handle = 0;
    uint16_t right_cis_handle = 0;
    for (auto const& info : group->stream_conf.stream_params.source.stream_config.stream_map) {
      // Use the left channel decoder for the Mono Audio microphone
      auto is_mono = info.audio_channel_allocation ==
                     bluetooth::le_audio::codec_spec_conf::kLeAudioLocationMonoAudio;
      if (is_mono || (info.audio_channel_allocation &
                      bluetooth::le_audio::codec_spec_conf::kLeAudioLocationAnyLeft)) {
        left_cis_handle = info.stream_handle;
      }
      if (info.audio_channel_allocation &
          bluetooth::le_audio::codec_spec_conf::kLeAudioLocationAnyRight) {
        right_cis_handle = info.stream_handle;
      }
    }

    auto decoder = sw_dec_left.get();
    if (cis_conn_hdl == left_cis_handle) {
      decoder = sw_dec_left.get();
    } else if (cis_conn_hdl == right_cis_handle) {
      decoder = sw_dec_right.get();
    } else {
      log::error("Received data for unknown handle: {:04x}", cis_conn_hdl);
      return;
    }

    if (!left_cis_handle || !right_cis_handle) {
      /* mono or just one device connected */
      decoder->Decode(data, size);
      SendAudioDataToAF(&decoder->GetOutputBuffer());
      return;
    }
    /* both devices are connected */

    if (cached_channel_ == nullptr || cached_channel_->GetOutputBuffer().empty()) {
      /* First packet received, cache it. We need both channel data to send it
       * to AF. */
      decoder->Decode(data, size);
      cached_channel_timestamp_ = timestamp;
      cached_channel_ = decoder;
      return;
    }

    /* We received either data for the other audio channel, or another
     * packet for same channel */
    if (cached_channel_ != decoder) {
      /* It's data for the 2nd channel */
      if (timestamp == cached_channel_timestamp_) {
        /* Ready to mix data and send out to AF */
        decoder->Decode(data, size);
        SendAudioDataToAF(&sw_dec_left->GetOutputBuffer(), &sw_dec_right->GetOutputBuffer());

        CleanCachedMicrophoneData();
        return;
      }

      /* 2nd Channel is in the future compared to the cached data.
       Send the cached data to AF, and keep the new channel data in cache.
       This should happen only during stream setup */
      SendAudioDataToAF(&decoder->GetOutputBuffer());

      decoder->Decode(data, size);
      cached_channel_timestamp_ = timestamp;
      cached_channel_ = decoder;
      return;
    }

    /* Data for same channel received. 2nd channel is down/not sending
     * data */

    /* Send the cached data out */
    SendAudioDataToAF(&decoder->GetOutputBuffer());

    /* Cache the data in case 2nd channel connects */
    decoder->Decode(data, size);
    cached_channel_timestamp_ = timestamp;
    cached_channel_ = decoder;
  }

  void SendAudioDataToAF(std::vector<int16_t>* left, std::vector<int16_t>* right = nullptr) {
    uint16_t to_write = 0;
    uint16_t written = 0;

    bool af_is_stereo = (audio_framework_sink_config.num_channels == 2);
    bool bt_got_stereo = (left != nullptr) & (right != nullptr);

    if (!af_is_stereo) {
      if (!bt_got_stereo) {
        std::vector<int16_t>* mono = left ? left : right;
        /* mono audio over bluetooth, audio framework expects mono */
        to_write = sizeof(int16_t) * mono->size();
        written = le_audio_sink_hal_client_->SendData(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mono->data()), to_write));
      } else {
        /* stereo audio over bluetooth, audio framework expects mono */
        for (size_t i = 0; i < left->size(); i++) {
          (*left)[i] = ((*left)[i] + (*right)[i]) / 2;
        }
        to_write = sizeof(int16_t) * left->size();
        written = le_audio_sink_hal_client_->SendData(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(left->data()), to_write));
      }
    } else {
      /* mono audio over bluetooth, audio framework expects stereo
       * Here we handle stream without checking bt_got_stereo flag.
       */
      const size_t mono_size = left ? left->size() : right->size();
      std::vector<uint16_t> mixed(mono_size * 2);

      for (size_t i = 0; i < mono_size; i++) {
        mixed[2 * i] = left ? (*left)[i] : (*right)[i];
        mixed[2 * i + 1] = right ? (*right)[i] : (*left)[i];
      }
      to_write = sizeof(int16_t) * mixed.size();
      written = le_audio_sink_hal_client_->SendData(
              std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(mixed.data()), to_write));
    }

    /* TODO: What to do if not all data sinked ? */
    if (written != to_write) {
      log::error("not all data sinked");
    }
  }

  void NotifyNonSuspendedReconfigComplete() {
    if (CodecManager::GetInstance()->GetCodecLocation() !=
        bluetooth::le_audio::types::CodecLocation::ADSP) {
      return;
    }
    if (audio_sender_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              "IsoReconfigCompleteLocalSource",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      le_audio_source_hal_client_->NotifyNonSuspendedReconfigComplete();
    }
    if (audio_receiver_state_ > AudioState::IDLE) {
      LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                              "IsoReconfigCompleteLocalSink",
                                              "r_state: " + ToString(audio_receiver_state_) +
                                                      "s_state: " + ToString(audio_sender_state_));
      le_audio_sink_hal_client_->NotifyNonSuspendedReconfigComplete();
    }
  }

  void ConfirmLocalAudioSourceStreamingRequest(bool force) {
    if(le_audio_source_hal_client_) {
      le_audio_source_hal_client_->ConfirmStreamingRequest(force);
    }

    LeAudioLogHistory::Get()->AddLogHistory(
            kLogBtCallAf, active_group_id_, RawAddress::kEmpty, kLogAfResumeConfirm + "LocalSource",
            "s_state: " + ToString(audio_sender_state_) + "-> STARTED");

    SetAudioSenderState(AudioState::STARTED);
  }

  void ConfirmLocalAudioSinkStreamingRequest(bool force) {
    if(le_audio_sink_hal_client_) {
      le_audio_sink_hal_client_->ConfirmStreamingRequest(force);
    }

    LeAudioLogHistory::Get()->AddLogHistory(
            kLogBtCallAf, active_group_id_, RawAddress::kEmpty, kLogAfResumeConfirm + "LocalSink",
            "r_state: " + ToString(audio_receiver_state_) + "-> STARTED");

    SetAudioReceiverState(AudioState::STARTED);
  }

  void ConfirmLocalAudioSourceStartRequestAndUpdateConfig(LeAudioDeviceGroup* group,
                                                          bool force_update = false) {
    uint16_t remote_delay_ms =
            group->GetRemoteDelay(bluetooth::le_audio::types::kLeAudioDirectionSink);

    le_audio_source_hal_client_->UpdateRemoteDelay(remote_delay_ms);

    /* We update the target audio allocation before streamStarted so that the CodecManager would
     * already know how to configure the encoder once we confirm the streaming request. */
    CodecManager::GetInstance()->UpdateActiveAudioConfig(
            group->stream_conf.stream_params,
            group->stream_conf.codec_id,
            [weak_ptr = weak_factory_.GetWeakPtr()](
                    const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
              if (weak_ptr) {
                weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
              }
            },
            ::bluetooth::le_audio::types::kLeAudioDirectionSink, force_update);

    ConfirmLocalAudioSourceStreamingRequest(false);

    /* After confirming the streaming request, if no Stream Active API is available, we need to
     * send an additional update with the currently active audio channel configuration (in case one
     * of the earbuds is not yet connected) so that the offloader would know if any channel mixing
     * (and sending joint-stereo to one CIS) is required until the other bud joins the stream.
     * NOTE: With the Stream Active API available, both information is passed with the initial call.
     */
    if (!LeAudioHalVerifier::SupportsStreamActiveApi()) {
      CodecManager::GetInstance()->UpdateActiveAudioConfig(
              group->stream_conf.stream_params, group->stream_conf.codec_id,
              [weak_ptr = weak_factory_.GetWeakPtr()](
                      const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
                if (weak_ptr) {
                  weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
                }
              },
              bluetooth::le_audio::types::kLeAudioDirectionSink, force_update);
    }

    if (!bluetooth::os::GetSystemPropertyBool("persist.vendor.qcom.bluetooth.vsc_enabled", false)) {
      LeAudioDevice* device = group->GetFirstActiveDevice();
      if (!device) {
        log::error("No active device in group {}", group->group_id_);
        return;
      }
      int group_id = group->group_id_;

      if (group->cig.GetCises().empty()) {
        log::error("No CIS established for group {}", group_id);
        return;
      }

      if ((configuration_context_type_ == LeAudioContextType::MEDIA) ||
          (configuration_context_type_ == LeAudioContextType::GAME)) {
        // Send vendor specific command for codec mode
        uint8_t update_value =
            (configuration_context_type_ == LeAudioContextType::MEDIA) ? 0x01 : 0x02;

        log::warn("Send VSC Cmd for Encoder Limits for group {}, mode value {}",
                group_id, update_value);
        uint8_t param_arr[7];
        uint8_t *p = param_arr;

        UINT8_TO_STREAM(p, 0x24); //sub-opcode
        UINT8_TO_STREAM(p, group_id);
        UINT8_TO_STREAM(p, group->cig.GetCises()[0].id);
        UINT8_TO_STREAM(p, 1); //numlimits

        UINT8_TO_STREAM(p, 0x3);
        UINT8_TO_STREAM(p, 0x1);
        UINT8_TO_STREAM(p, update_value);

        bluetooth::legacy::hci::GetInterface().SendVendorSpecificCmd(
            HCI_VS_QBCE_OCF, 7, param_arr, NULL);
      }

      auto* ase = device->GetFirstActiveAse();
      if (ase && ase->is_vsmetadata_available) {
        for (const struct bluetooth::le_audio::types::cis& cis : group->cig.GetCises()) {
          UpdateEncoderParams(group_id, cis.id, ase->vs_metadata);
          ase->is_vsmetadata_available = false;
        }
      }
    }
  }

  void StartSendingAudio(int group_id) {
    log::info("");

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    LeAudioDevice* device = group->GetFirstActiveDevice();
    log::assert_that(device, "Shouldn't be called without an active device.");

    /* Assume 2 ases max just for now. */
    auto* stream_conf = GetStreamSinkConfiguration(group);
    if (stream_conf == nullptr) {
      log::error("could not get sink configuration");
      groupStateMachine_->StopStream(group);
      return;
    }

    log::verbose("Sink stream config (#{}):",
                 static_cast<int>(stream_conf->stream_params.sink.stream_config.stream_map.size()));
    log::verbose("Sink bits_per_sample: {}, sampling_frequency_hz: {}",
                 stream_conf->stream_params.sink.stream_config.bits_per_sample,
                 stream_conf->stream_params.sink.stream_config.sampling_frequency_hz);
    log::verbose("Sink frame_duration_us: {}, octets_per_codec_frame: {}",
                 stream_conf->stream_params.sink.stream_config.frame_duration_us,
                 stream_conf->stream_params.sink.stream_config.octets_per_codec_frame);
    log::verbose("Sink codec_frames_blocks_per_sdu: {}, upsn: {}",
                 stream_conf->stream_params.sink.stream_config.codec_frames_blocks_per_sdu,
                 stream_conf->stream_params.sink.stream_config.update_packet_sequence_number);
    for (auto info : stream_conf->stream_params.sink.stream_config.stream_map) {
      log::verbose("Cis handle: 0x{:02x}, allocation 0x{:04x}", info.stream_handle,
                   info.audio_channel_allocation);
    }
    log::verbose(
            "Source stream config (#{}):",
            static_cast<int>(stream_conf->stream_params.source.stream_config.stream_map.size()));
    log::verbose("Source bits_per_sample: {}, sampling_frequency_hz: {}",
                 stream_conf->stream_params.source.stream_config.bits_per_sample,
                 stream_conf->stream_params.source.stream_config.sampling_frequency_hz);
    log::verbose("Source frame_duration_us: {}, octets_per_codec_frame: {}",
                 stream_conf->stream_params.source.stream_config.frame_duration_us,
                 stream_conf->stream_params.source.stream_config.octets_per_codec_frame);
    log::verbose("Source codec_frames_blocks_per_sdu: {}, upsn: {}",
                 stream_conf->stream_params.source.stream_config.codec_frames_blocks_per_sdu,
                 stream_conf->stream_params.source.stream_config.update_packet_sequence_number);
    for (auto info : stream_conf->stream_params.source.stream_config.stream_map) {
      log::verbose("Cis handle: 0x{:02x}, allocation 0x{:04x}", info.stream_handle,
                   info.audio_channel_allocation);
    }

    if (CodecManager::GetInstance()->GetCodecLocation() ==
        bluetooth::le_audio::types::CodecLocation::HOST) {
      current_encoder_config_ = group->GetAudioSessionCodecConfigForDirection(
              configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSink);

      if (sw_enc_left || sw_enc_right) {
        log::warn("The encoder instance already exists. Resetting for new config.");
        sw_enc_left.reset();
        sw_enc_right.reset();
      }
      sw_enc_left = bluetooth::le_audio::CodecInterface::CreateInstance(stream_conf->codec_id);
      auto codec_status =
              sw_enc_left->InitEncoder(audio_framework_source_config, current_encoder_config_);
      if (codec_status != bluetooth::le_audio::CodecInterface::Status::STATUS_OK) {
        log::error("Left channel codec setup failed with err: {}", codec_status);
        groupStateMachine_->StopStream(group);
        return;
      }

      sw_enc_right = bluetooth::le_audio::CodecInterface::CreateInstance(stream_conf->codec_id);
      codec_status =
              sw_enc_right->InitEncoder(audio_framework_source_config, current_encoder_config_);
      if (codec_status != bluetooth::le_audio::CodecInterface::Status::STATUS_OK) {
        log::error("Right channel codec setup failed with err: {}", codec_status);
        groupStateMachine_->StopStream(group);
        return;
      }
    }

    if (audio_sender_state_ == AudioState::ISO_PARAMETER_UPDATE_TRANSITION &&
        !IsoUpdatePolicy::IsSuspensionRequired(*group)) {
      SetAudioSenderState(AudioState::STARTED);
    } else {
      ConfirmLocalAudioSourceStartRequestAndUpdateConfig(group);
    }
    notifyAudioLocalSource(UnicastMonitorModeStatus::STREAMING);
  }

  const struct bluetooth::le_audio::stream_configuration* GetStreamSourceConfiguration(
          LeAudioDeviceGroup* group) {
    const struct bluetooth::le_audio::stream_configuration* stream_conf = &group->stream_conf;
    if (stream_conf->stream_params.source.stream_config.stream_map.size() == 0) {
      return nullptr;
    }
    log::info("configuration: {}", stream_conf->conf->name);
    return stream_conf;
  }

  void ConfirmLocalAudioSinkStartRequestAndUpdateConfig(LeAudioDeviceGroup* group,
                                                        bool force_update = false) {
    uint16_t remote_delay_ms =
            group->GetRemoteDelay(bluetooth::le_audio::types::kLeAudioDirectionSource);

    le_audio_sink_hal_client_->UpdateRemoteDelay(remote_delay_ms);

    /* We update the target audio allocation before streamStarted so that the CodecManager would
     * already know how to configure the encoder once we confirm the streaming request.*/
    /* Updating both Sink and Source config as start for decoding may come first and both
     * direction config would be required. */
    CodecManager::GetInstance()->UpdateActiveAudioConfig(
            group->stream_conf.stream_params, group->stream_conf.codec_id,
            [weak_ptr = weak_factory_.GetWeakPtr()](
                    const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
              if (weak_ptr) {
                weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
              }
            },
            ::bluetooth::le_audio::types::kLeAudioDirectionSource |
                    ::bluetooth::le_audio::types::kLeAudioDirectionSink,
            force_update);

    ConfirmLocalAudioSinkStreamingRequest(false);

    /* After confirming the streaming request, if no Stream Active API is available, we need to
     * send an additional update with the currently active audio channel configuration (in case one
     * of the earbuds is not yet connected) so that the offloader would know if any channel mixing
     * (and sending joint-stereo to one CIS) is required until the other bud joins the stream.
     * NOTE: With the Stream Active API available, both information is passed with the initial call.
     */
    if (!LeAudioHalVerifier::SupportsStreamActiveApi()) {
      CodecManager::GetInstance()->UpdateActiveAudioConfig(
              group->stream_conf.stream_params, group->stream_conf.codec_id,
              [weak_ptr = weak_factory_.GetWeakPtr()](
                      const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
                if (weak_ptr) {
                  weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
                }
              },
              bluetooth::le_audio::types::kLeAudioDirectionSource, force_update);
    }
  }

  void StartReceivingAudio(int group_id) {
    log::info("");

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    auto* stream_conf = GetStreamSourceConfiguration(group);
    if (!stream_conf) {
      log::warn(
              "Could not get source configuration for group {} probably microphone not configured",
              active_group_id_);
      groupStateMachine_->StopStream(group);
      return;
    }

    CleanCachedMicrophoneData();

    if (CodecManager::GetInstance()->GetCodecLocation() ==
        bluetooth::le_audio::types::CodecLocation::HOST) {
      current_decoder_config_ = group->GetAudioSessionCodecConfigForDirection(
              configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSource);

      if (sw_dec_left.get() || sw_dec_right.get()) {
        log::warn("The decoder instance should have been already released.");
      }
      sw_dec_left = bluetooth::le_audio::CodecInterface::CreateInstance(stream_conf->codec_id);
      auto codec_status =
              sw_dec_left->InitDecoder(current_decoder_config_, audio_framework_sink_config);
      if (codec_status != bluetooth::le_audio::CodecInterface::Status::STATUS_OK) {
        log::error("Left channel codec setup failed with err: {}", codec_status);
        groupStateMachine_->StopStream(group);
        return;
      }

      sw_dec_right = bluetooth::le_audio::CodecInterface::CreateInstance(stream_conf->codec_id);
      codec_status =
              sw_dec_right->InitDecoder(current_decoder_config_, audio_framework_sink_config);
      if (codec_status != bluetooth::le_audio::CodecInterface::Status::STATUS_OK) {
        log::error("Right channel codec setup failed with err: {}", codec_status);
        groupStateMachine_->StopStream(group);
        return;
      }
    }

    ConfirmLocalAudioSinkStartRequestAndUpdateConfig(group);
    notifyAudioLocalSink(UnicastMonitorModeStatus::STREAMING);
  }

  void SuspendAudio(void) {
    CancelStreamingRequest();

    if (sw_enc_left) {
      sw_enc_left.reset();
    }
    if (sw_enc_right) {
      sw_enc_right.reset();
    }
    if (sw_dec_left) {
      sw_dec_left.reset();
    }
    if (sw_dec_right) {
      sw_dec_right.reset();
    }
    CleanCachedMicrophoneData();
  }

  void StopAudio(void) {
    SuspendAudio();
    stack::l2cap::get_interface().L2CA_SetEcosystemBaseInterval(0 /* clear recommendation */);
  }

  void printCurrentStreamConfiguration(std::stringstream& stream) {
    auto config_printer = [&stream](LeAudioCodecConfiguration& conf) {
      stream << "    sample rate: " << +conf.sample_rate << ", chan: " << +conf.num_channels
             << ", bits: " << +conf.bits_per_sample
             << ", data_interval_us: " << +conf.data_interval_us << "\n";
    };

    stream << "  AF playback codec config:\n";
    stream << "    audio sender state: " << audio_sender_state_ << "\n";
    config_printer(audio_framework_source_config);

    stream << "  AF recording codec config:\n";
    stream << "    audio receiver state: " << audio_receiver_state_ << "\n";
    config_printer(audio_framework_sink_config);

    if (CodecManager::GetInstance()->GetCodecLocation() ==
        bluetooth::le_audio::types::CodecLocation::HOST) {
      stream << "  SW Encoding codec config:\n";
      config_printer(current_encoder_config_);

      stream << "  SW Decoding codec config:\n";
      config_printer(current_decoder_config_);
    }
  }

  void Dump(int fd) {
    std::stringstream stream;

    stream << "  Active group (gID): " << +active_group_id_ << "\n";
    stream << "  GATT App ID: " << +app_id_ << "\n";
    stream << "  Modes: " << (in_call_ ? "In Call" : "No Calls") << ", GAME "
           << (audioContextTypeManager_->IsInGame() ? "ON" : "OFF")
           << (audioContextTypeManager_->IsGameInBackground() ? " (background)" : "") << ", VA "
           << (audioContextTypeManager_->IsInVoiceAssistant() ? "ON" : "OFF") << "\n";
    stream << "  Reconnection mode: Targeted Announcements\n";
    stream << "  Current scenario: " << bluetooth::common::ToString(configuration_context_type_)
           << " (" << loghex(static_cast<uint16_t>(configuration_context_type_)) << ")\n";
    stream << "  Playback metadata context type mask: "
           << local_metadata_context_types_.source.to_string() << "\n";
    stream << "  Recording metadata context type mask: "
           << local_metadata_context_types_.sink.to_string() << "\n";

    stream << "  Playback monitor mode: " << (source_monitor_mode_ ? "true" : "false") << "\n";
    if (source_monitor_notified_status_) {
      stream << "/r, notified state: " << static_cast<int>(source_monitor_notified_status_.value())
             << "\n";
    }
    stream << "  Recording monitor mode: " << (sink_monitor_mode_ ? "true" : "false") << "\n";
    if (sink_monitor_notified_status_) {
      stream << "/r, notified state: " << static_cast<int>(sink_monitor_notified_status_.value())
             << "\n";
    }

    auto codec_loc = CodecManager::GetInstance()->GetCodecLocation();
    if (codec_loc == bluetooth::le_audio::types::CodecLocation::HOST) {
      stream << "  Codec location: HOST\n";
    } else if (codec_loc == bluetooth::le_audio::types::CodecLocation::CONTROLLER) {
      stream << "  Codec location: CONTROLLER\n";
    } else if (codec_loc == bluetooth::le_audio::types::CodecLocation::ADSP) {
      stream << "  Codec location: ADSP"
             << (CodecManager::GetInstance()->IsUsingCodecExtensibility() ? " (codec extensibility)"
                                                                          : "")
             << (audio_hal_is_capable_to_send_empty_metadata_
                         ? " "
                         : ", note: cannot send empty metadata.")
             << "\n";
    } else {
      dprintf(fd, "  Codec location: UNKNOWN\n");
    }

    printCurrentStreamConfiguration(stream);
    stream << "  Stream creation speed: ";
    for (auto t : stream_speed_history_) {
      t.Dump(stream);
      stream << "\n\t\t\t ";
    }
    stream << "\n";

    stream << "  AudioDev active speed: ";
    for (auto t : audio_dev_active_tracker_history_) {
      t.Dump(stream);
      stream << "\n\t\t\t ";
    }
    stream << "\n";

    aseGroups_.Dump(stream, active_group_id_);
    stream << "\n ";
    stream << "  Not grouped devices:\n";
    leAudioDevices_.Dump(stream, bluetooth::groups::kGroupUnknown);

    aseGroups_.DumpCachedConfigurations(stream);
    dprintf(fd, "%s", stream.str().c_str());

    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->DebugDump(fd);
    }
  }

  void Cleanup() {
    StopVbcCloseTimeout();
    StopSuspendTimeout();

    if (active_group_id_ != bluetooth::groups::kGroupUnknown) {
      /* Bluetooth turned off while streaming */
      StopAudio();
      ClientAudioInterfaceRelease();
    }

    SetUnicastMonitorMode(bluetooth::le_audio::types::kLeAudioDirectionBoth, false);

    groupStateMachine_->Cleanup();
    aseGroups_.Cleanup();
    lastNotifiedGroupStreamStatusMap_.clear();
    leAudioDevices_.Cleanup(app_id_);
    if (app_id_) {
      BTA_GATTC_AppDeregister(app_id_);
    }

    if (leAudioHealthStatus_) {
      leAudioHealthStatus_->Cleanup();
    }
  }

  AudioReconfigurationResult UpdateConfigAndCheckIfReconfigurationIsNeeded(
          LeAudioDeviceGroup* group, LeAudioContextType context_type) {
    log::verbose("Checking whether to reconfigure from {} to {}",
                 ToString(configuration_context_type_), ToString(context_type));

    auto audio_set_conf = group->GetConfiguration(context_type);
    if (!audio_set_conf) {
      return AudioReconfigurationResult::RECONFIGURATION_NOT_POSSIBLE;
    }

    if (group->IsSeamlessSupported()) {
      return AudioReconfigurationResult::RECONFIGURATION_NOT_NEEDED;
    }

    auto const dsa_reconfigure_needed = DsaReconfigureNeeded(group, context_type);
    if (group->IsGroupConfiguredTo(*audio_set_conf) && !dsa_reconfigure_needed) {
      bool force_reconfiguration = false;
      // Assign the new configuration context as it reprents the current
      // use case even when it eventually ends up being the exact same
      // codec and qos configuration.
      if (configuration_context_type_ != context_type) {
        if ((configuration_context_type_ == LeAudioContextType::VOICEASSISTANTS ||
             configuration_context_type_ == LeAudioContextType::CONVERSATIONAL) &&
            (context_type == LeAudioContextType::CONVERSATIONAL ||
             context_type == LeAudioContextType::VOICEASSISTANTS)) {
          force_reconfiguration = true;
        }
        setConfigurationContextType(context_type);
        group->SetConfigurationContextType(context_type);
      }

      log::info("force_reconfiguration: {}", force_reconfiguration);
      if (force_reconfiguration) {
        log::info("Forcing reconfiguration for context: {}", ToString(context_type));
      } else {
        return AudioReconfigurationResult::RECONFIGURATION_NOT_NEEDED;
      }
    }

    log::info("Session reconfiguration needed group: {} for context type: {}", group->group_id_,
              ToString(context_type));
    if (dsa_reconfigure_needed) {
      log::debug("Invalidate current {} configuration for DSA mode change",
                 common::ToString(context_type));
      group->InvalidateCachedConfigurations(context_type);
    }

    setConfigurationContextType(context_type);

    uint16_t context_update_ = LeAudioContextToIntContent(configuration_context_type_);
    log::info("OnMetadataUpdate for context type: {}", ToHexString(context_type));
    callbacks_->OnMetadataUpdate(context_update_);

    // Note: The local sink config is based on remote device's source config
    //       and vice versa.
    current_decoder_config_ = group->GetAudioSessionCodecConfigForDirection(
            context_type, bluetooth::le_audio::types::kLeAudioDirectionSource);
    current_encoder_config_ = group->GetAudioSessionCodecConfigForDirection(
            context_type, bluetooth::le_audio::types::kLeAudioDirectionSink);
    return AudioReconfigurationResult::RECONFIGURATION_NEEDED;
  }

  bool isLeXtransportAvailable(LeAudioDeviceGroup* group) {
     if (bluetooth::os::GetSystemPropertyBool("persist.vendor.qcom.bluetooth.vsc_enabled", false)) {
       log::info("hci_vendor_specific_extension enabled");
       return true;
     }
     LeAudioDevice* leAudioDevice = group->GetFirstDevice();
     if (!leAudioDevice) return false;
     do {
       auto address = leAudioDevice->address_;
       auto it = std::find(lexAvailableTransportDevices_.begin(),
           lexAvailableTransportDevices_.end(), address);
       if (it != lexAvailableTransportDevices_.end()) {
           log::info("LeX transport available to stream.");
           return true;
       }
     } while ((leAudioDevice = group->GetNextDevice(leAudioDevice)));
     log::info("No transport is available.");
     return false;
  }

  void handleInvalidContextTypeResumeRequest(LeAudioDeviceGroup* group,
                                             LeAudioContextType requested_context_type) {
    log::warn("Requested context type {} not available on the remote side for group: {}",
              common::ToString(requested_context_type), group->group_id_);

    /* When source monitor is enabled, that means that we don't want to notify healf module about
     * this incident. This is because LeAudioService will already handle this case.
     */
    if (source_monitor_mode_) {
      notifyAudioLocalSource(UnicastMonitorModeStatus::STREAMING_REQUESTED_NO_CONTEXT_VALIDATE);
      return;
    }

    bool should_report = true;
    if (com_android_bluetooth_flags_leaudio_fix_low_prio_contexts_handling()) {
      auto low_prio_contexts = LeAudioContextType::SOUNDEFFECTS | LeAudioContextType::NOTIFICATIONS;
      if (low_prio_contexts.test(requested_context_type)) {
        should_report = false;
      }
    }

    if (leAudioHealthStatus_ && !group->IsStreaming() && should_report) {
      leAudioHealthStatus_->AddStatisticForGroup(
              group, LeAudioHealthGroupStatType::STREAM_CONTEXT_NOT_AVAILABLE);
    }
  }

  /* Returns true if stream is started */
  bool OnAudioResume(LeAudioDeviceGroup* group, int local_direction) {
    auto remote_direction = (local_direction == bluetooth::le_audio::types::kLeAudioDirectionSink
                                     ? bluetooth::le_audio::types::kLeAudioDirectionSource
                                     : bluetooth::le_audio::types::kLeAudioDirectionSink);

    log::debug("configuration_context_type_= {}.", ToString(configuration_context_type_));
    log::debug(" is_local_sink_metadata_available_= {}.",
                               is_local_sink_metadata_available_);
    log::debug("remote_direction= {}",
               (remote_direction == bluetooth::le_audio::types::kLeAudioDirectionSource ? "Source"
                                                                                        : "Sink"));
    auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(remote_direction));
    auto remote_contexts = config.second;
    if (configuration_context_type_ == LeAudioContextType::LIVE &&
        remote_direction == bluetooth::le_audio::types::kLeAudioDirectionSink) {
      const auto is_sink_config_supported_curr_context = group->HasCodecConfigurationForDirection(
              configuration_context_type_, remote_direction);
      log::debug("is_sink_config_supported_curr_context= {}.",
                 ToString(is_sink_config_supported_curr_context));
      if (is_sink_config_supported_curr_context) {
        auto local_config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(local_direction));
        remote_contexts = local_config.second;
      }
    } else if (( is_local_sink_metadata_available_ == false) &&
               (configuration_context_type_ == LeAudioContextType::GAME) &&
               (remote_direction == bluetooth::le_audio::types::kLeAudioDirectionSource)) {
      log::debug("Ensuring to saty in VBC path.");
      auto local_config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(local_direction));
      remote_contexts = local_config.second;
    }

    bool isPtsContextsEnforced = bluetooth::os::GetSystemPropertyBool(
            "persist.bluetooth.leaudio.enforce.contexts.pts", false);
    if (!remote_contexts.sink.any() && !remote_contexts.source.any() && !isPtsContextsEnforced) {
      handleInvalidContextTypeResumeRequest(group, config.first);
      return false;
    }

    if (group->GetFirstDevice()->isLeXDevice() && !isLeXtransportAvailable(group)) {
      return false;
    }

    auto configuration_context = configuration_context_type_;
    configuration_context = config.first;
    return GroupStream(group, configuration_context, remote_contexts);
  }

  void OnAudioSuspend() {
    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      log::warn(", there is no longer active group");
      return;
    }

    if (stack_config_get_interface()->get_pts_le_audio_disable_ases_before_stopping()) {
      log::info("Stream disable_timer_ started");
      if (alarm_is_scheduled(disable_timer_)) {
        alarm_cancel(disable_timer_);
      }

      alarm_set_on_mloop(
              disable_timer_, kAudioDisableTimeoutMs,
              [](void* data) {
                if (instance) {
                  auto const group_id = PTR_TO_INT(data);
                  log::debug("No resume request received. Suspend the group ID: {}", group_id);
                  instance->GroupSuspend(group_id);
                }
              },
              INT_TO_PTR(active_group_id_));
    }

    StartSuspendTimeout();
  }

  void OnLocalAudioServerRestart() {
    log::info("");
    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
      return;
    }
    group->UpdateAudioSetConfigurationCache(LeAudioContextType::SOUNDEFFECTS);
    group->UpdateAudioSetConfigurationCache(LeAudioContextType::MEDIA);
    group->UpdateAudioSetConfigurationCache(LeAudioContextType::CONVERSATIONAL);
    group->UpdateCisConfiguration(bluetooth::le_audio::types::kLeAudioDirectionSink);
    CodecManager::GetInstance()->UpdateActiveAudioConfig(
      group->stream_conf.stream_params, group->stream_conf.codec_id,
      [weak_ptr = weak_factory_.GetWeakPtr()](
              const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
        if (weak_ptr) {
          weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
        }
      });
  }

  void OnLocalAudioSourceSuspend() {
    log::info("active group_id: {}, IN: audio_receiver_state_: {}, audio_sender_state_: {}",
              active_group_id_, ToString(audio_receiver_state_), ToString(audio_sender_state_));
    LeAudioLogHistory::Get()->AddLogHistory(kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
                                            kLogAfSuspend + "LocalSource",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    ", s_state: " + ToString(audio_sender_state_));

    audio_dev_active_tracker_.LogAHALSuspendOperation(
            active_group_id_, bluetooth::le_audio::types::kLeAudioDirectionSource);

    /* Note: This callback is from audio hal driver.
     * Bluetooth peer is a Sink for Audio Framework.
     * e.g. Peer is a speaker
     */
    switch (audio_sender_state_) {
      case AudioState::READY_TO_START:
      case AudioState::STARTED:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
        SetAudioSenderState(AudioState::READY_TO_RELEASE);
        break;
      case AudioState::RELEASING:
        // ensures ASEs moved to codecconfigured state and ack to MM.
        defer_source_suspend_ack_until_stop_ = true;
        return;
      case AudioState::IDLE:
        if (audio_receiver_state_ == AudioState::READY_TO_RELEASE) {
          defer_source_suspend_ack_until_stop_ = true;
          OnAudioSuspend();
        } else {
          ackHalSuspendRequest(true);
        }
        return;
      case AudioState::READY_TO_RELEASE:
        break;
    }

    /* Last suspends group - triggers group stop */
    switch (audio_receiver_state_) {
      case AudioState::IDLE:
      case AudioState::READY_TO_RELEASE:
        defer_source_suspend_ack_until_stop_ = true;
        OnAudioSuspend();
        bluetooth::le_audio::MetricsCollector::Get()->OnStreamEnded(active_group_id_);
        break;
      case AudioState::STARTED: {
        auto group = aseGroups_.FindById(active_group_id_);
        if (isDynamicDirectionsEnabled(group)) {
          groupStateMachine_->DisableStreamingDirection(
                  group, bluetooth::le_audio::types::kLeAudioDirectionSink);
        } else {
          ackHalSuspendRequest(true);
        }
        break;
      }
      default:
        ackHalSuspendRequest(true);
        break;
    };

    log::info("OUT: audio_receiver_state_: {},  audio_sender_state_: {}",
              ToString(audio_receiver_state_), ToString(audio_sender_state_));

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfSuspendConfirm + "LocalSource",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    "s_state: " + ToString(audio_sender_state_));
  }

  void ackHalSuspendRequest(bool source) {
    log::info("source: {}", source);
    // In VBC and Call streaming cases, send immediate ack
    // for the first initiate suspsend.
    if (source) {
      if (le_audio_source_hal_client_) {
        log::info("calling source ConfirmSuspendRequest");
        le_audio_source_hal_client_->ConfirmSuspendRequest();
      }
    } else {
      if (le_audio_sink_hal_client_) {
        log::info("calling sink ConfirmSuspendRequest");
        le_audio_sink_hal_client_->ConfirmSuspendRequest();
      }
    }
  }

  void startSendingAudioWrapper(LeAudioDeviceGroup* group) {
    if (!isDynamicDirectionsEnabled(group)) {
      StartSendingAudio(group->group_id_);
      return;
    }

    auto remote_direction = bluetooth::le_audio::types::kLeAudioDirectionSink;

    if (group->GetActiveEnabledDirections() & remote_direction) {
      log::info("Remote Sink Direction already enabled for group_id: {}", group->group_id_);
      StartSendingAudio(group->group_id_);
    } else {
      log::info("Remote Sink Direction needs to be enabled first for group_id: {}",
                group->group_id_);
      if (!groupStateMachine_->EnableStreamingDirection(group, remote_direction)) {
        log::error("Could not re-enable streaming direction for group_id: {}", group->group_id_);
        CancelLocalAudioSourceStreamingRequest();
      }
    }
  }

  void startReceivingAudioWrapper(LeAudioDeviceGroup* group) {
    if (!isDynamicDirectionsEnabled(group)) {
      StartReceivingAudio(group->group_id_);
      return;
    }

    auto remote_direction = bluetooth::le_audio::types::kLeAudioDirectionSource;

    if (group->GetActiveEnabledDirections() & remote_direction) {
      log::info("Remote Source Direction already enabled for group_id: {}", group->group_id_);
      StartReceivingAudio(group->group_id_);
    } else {
      log::info("Remote Source Direction needs to be enabled first for group_id: {}",
                group->group_id_);
      if (!groupStateMachine_->EnableStreamingDirection(group, remote_direction)) {
        log::error("Could not re-enable streaming direction for group_id: {}", group->group_id_);
        CancelLocalAudioSinkStreamingRequest();
      }
    }
  }

  bool reenableDirectionIfNeeded(LeAudioDeviceGroup* group, uint8_t remote_direction) {
    if (!isDynamicDirectionsEnabled(group)) {
      /* When dynamic directions are not enabled, all directions are enabled. */
      return true;
    }
    return groupStateMachine_->EnableStreamingDirection(group, remote_direction);
  }

  void LogStreamStarted(LeAudioDeviceGroup* group, int active_group_id,
                        LeAudioContextType context_type) {
    if (!group) {
      return;
    }

    const auto& stream_conf = group->stream_conf;
    const auto& codec_id = stream_conf.codec_id;
    const auto& sink_config = stream_conf.stream_params.sink.stream_config;
    const auto& source_config = stream_conf.stream_params.source.stream_config;

    bluetooth::le_audio::LeAudioMetricsCodecInfo info = {
            .codec_format = codec_id.coding_format,
            .vendor_company_id = codec_id.vendor_company_id,
            .vendor_codec_id = codec_id.vendor_codec_id,
            .is_dsa_active = group->dsa_.active,
            .is_gmap_active = (context_type == LeAudioContextType::GAME) &&
                              group->IsGmapEnabled() && GmapClient::IsGmapClientEnabled() &&
                              GmapServer::IsGmapServerEnabled(),
    };
    if (!sink_config.stream_map.empty()) {
      info.sink_sampling_frequency_hz = sink_config.sampling_frequency_hz;
    }
    if (!source_config.stream_map.empty()) {
      info.source_sampling_frequency_hz = source_config.sampling_frequency_hz;
    }

    bluetooth::le_audio::MetricsCollector::Get()->OnStreamStarted(active_group_id, context_type,
                                                                  info);
  }

  void OnLocalAudioSourceResume() {
    log::info("active group_id: {}, IN: audio_receiver_state_: {}, audio_sender_state_: {}",
              active_group_id_, ToString(audio_receiver_state_), ToString(audio_sender_state_));
    LeAudioLogHistory::Get()->AddLogHistory(kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
                                            kLogAfResume + "LocalSource",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    ", s_state: " + ToString(audio_sender_state_));
    audio_dev_active_tracker_.LogAHALResumeOperation(
            active_group_id_, bluetooth::le_audio::types::kLeAudioDirectionSource);

    /* Note: This callback is from audio hal driver.
     * Bluetooth peer is a Sink for Audio Framework.
     * e.g. Peer is a speaker
     */
    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
      if (active_group_id_ != bluetooth::groups::kGroupUnknown) {
        CancelLocalAudioSourceStreamingRequest();
      }
      return;
    }
    auto upcoming_configuration_context_type = configuration_context_type_;

    group->ClearReconfigStartPendingDirs(bluetooth::le_audio::types::kLeAudioDirectionSink);

    if (configuration_context_type_ != LeAudioContextType::LIVE &&
        configuration_context_type_ != LeAudioContextType::GAME &&
        configuration_context_type_ != LeAudioContextType::CONVERSATIONAL &&
        audio_receiver_state_ == AudioState::IDLE &&
        !group->IsPendingConfiguration() &&
        !group->IsSuspendedForReconfiguration()) {
      local_metadata_context_types_.sink.clear();
      audioContextTypeManager_->SetDecodingSessionMetadata({});
    }

    /* Get configuration context type from the audioContextTypeManager only when it is unknown */
    auto [new_context_type, _] = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(
                           bluetooth::le_audio::types::kLeAudioDirectionSink));
    upcoming_configuration_context_type = new_context_type;

    log::info("Group state: {}, targetState: {},  upcoming_configuration_context_type_: {}",
              ToString(group->GetState()), ToString(group->GetTargetState()),
              ToString(upcoming_configuration_context_type));

    /* Group should not be resumed if:
     * - configured context type is not allowed
     * - updated metadata contains only not allowed context types
     */
    if (!group->GetAllowedContextMask(bluetooth::le_audio::types::kLeAudioDirectionSink)
                  .test_all(local_metadata_context_types_.source) ||
         !group->GetAllowedContextMask(bluetooth::le_audio::types::kLeAudioDirectionSink)
                  .test(upcoming_configuration_context_type)) {
      log::warn(
              "Block source resume request context types: {}, allowed context mask: {}, "
              "configured: {}",
              ToString(local_metadata_context_types_.source),
              ToString(group->GetAllowedContextMask(
                      bluetooth::le_audio::types::kLeAudioDirectionSink)),
              ToString(upcoming_configuration_context_type));
      CancelLocalAudioSourceStreamingRequestWithUnsupported();
      return;
    }

    // Without updatemetadata bt stack getting start from MM
    /*
     * In Bcacst -> Unicast switch, When either MT/MO call comes
     * configuration_context_type_ bydefault set to Unspecified and
     * remote_contexts set to conversational. This mimatch happens when config
     * selected on configuration_context_type_(for Media) and
     * enable op metadata(covsersational)
     */

    log::debug("is_src_metadata_updated_before_resume_: {}",
                                            is_src_metadata_updated_before_resume_);

    if (((IsInCall() || IsInVoipCall()) &&
        configuration_context_type_ != LeAudioContextType::CONVERSATIONAL) ||
        is_src_metadata_updated_before_resume_) {
      is_src_metadata_updated_before_resume_ = false;
      ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
    }

    bool isCapPts =
            bluetooth::os::GetSystemPropertyBool("persist.bluetooth.leaudio.cap.pts", false);
    /* Check if the device resume is allowed */
    if (!group->HasCodecConfigurationForDirection(
                upcoming_configuration_context_type,
                bluetooth::le_audio::types::kLeAudioDirectionSink) && !isCapPts) {
      log::error("invalid resume request for context type: {}",
                 ToString(upcoming_configuration_context_type));
      /* If lack of context type is an internal issue, let's don't report it as a remote issue
      if (audioContextTypeManager_->IsAnyMetadataSet(
                  bluetooth::le_audio::types::kLeAudioDirectionSource)) {
        handleInvalidContextTypeResumeRequest(group, upcoming_configuration_context_type);
      } else {
        log::warn("Audio HAL did not set metadata for local source");
      }
      */

      /* Some earbuds update available contexts when synced to non-collocated
       * broadcast, causing unicast resume to fail. In source monitor mode,
       * notify BASS to suspend broadcast receivers so the context can be
       * restored for unicast.
       */
      if (source_monitor_mode_ &&
              audioContextTypeManager_->IsAnyMetadataSet(
                      bluetooth::le_audio::types::kLeAudioDirectionSource)) {
        handleInvalidContextTypeResumeRequest(group, upcoming_configuration_context_type);
      }
      CancelLocalAudioSourceStreamingRequestWithUnsupported();
      return;
    }

    log::debug(
            "active_group_id: {}\n audio_receiver_state: {}\n audio_sender_state: "
            "{}\n upcoming_configuration_context_type: {}\n",
            active_group_id_, audio_receiver_state_, audio_sender_state_,
            ToString(upcoming_configuration_context_type));

    switch (audio_sender_state_) {
      case AudioState::STARTED:
        /* Looks like previous Confirm did not get to the Audio Framework*/
        ConfirmLocalAudioSourceStreamingRequest(false);
        break;
      case AudioState::IDLE: {
        switch (audio_receiver_state_) {
          case AudioState::IDLE:
            /* Let's set it before the OnAudioResume() as it is important in case group is already
             * in QoS Configured state so the state machine can get enabled directions correctly.
             */
            SetAudioSenderState(AudioState::READY_TO_START);

            /* Stream is not started. Try to do it.*/
            if (!OnAudioResume(group, bluetooth::le_audio::types::kLeAudioDirectionSource)) {
              CancelLocalAudioSourceStreamingRequest();
            }
            break;
          case AudioState::READY_TO_START:
            SetAudioSenderState(AudioState::READY_TO_START);
            if (!group->IsDirectionAvailableForConfiguration(
                        upcoming_configuration_context_type,
                        bluetooth::le_audio::types::kLeAudioDirectionSink)) {
              log::warn(
                      "sink is not configured.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(),
                      ToString(upcoming_configuration_context_type));
              group->PrintDebugState();
              SetConfigurationAndStopStreamWhenNeeded(group, upcoming_configuration_context_type);
            }
            break;
          case AudioState::STARTED:
          case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
            SetAudioSenderState(AudioState::READY_TO_START);
            /* If signalling part is completed trigger start sending audio
             * here, otherwise it'll be called on group streaming state callback
             */
            if (group->GetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
              if (group->IsDirectionAvailableForConfiguration(
                          upcoming_configuration_context_type,
                          bluetooth::le_audio::types::kLeAudioDirectionSink)) {
                startSendingAudioWrapper(group);
              } else {
                log::warn(
                        "sink is not configured.\n audio_receiver_state: {} "
                        "\naudio_sender_state: {}\n isPendingConfiguration: {}\n "
                        "Reconfiguring to {}",
                        ToString(audio_receiver_state_), ToString(audio_sender_state_),
                        group->IsPendingConfiguration(),
                        ToString(upcoming_configuration_context_type));
                group->PrintDebugState();
                SetConfigurationAndStopStreamWhenNeeded(group, upcoming_configuration_context_type);
              }
            } else {
              log::error(
                      "called in wrong state.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(),
                      ToString(upcoming_configuration_context_type));
              group->PrintDebugState();
              CancelStreamingRequest();
            }
            break;
          case AudioState::RELEASING:
            /* Group is reconfiguring, reassing state and wait for
             * the stream to be configured
             */
            SetAudioSenderState(audio_receiver_state_);
            break;
          case AudioState::READY_TO_RELEASE:
            /* If the other direction is streaming we can start sending audio */
            SetAudioSenderState(AudioState::READY_TO_START);

            if (group->GetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
              if (group->IsDirectionAvailableForConfiguration(
                          upcoming_configuration_context_type,
                          bluetooth::le_audio::types::kLeAudioDirectionSink)) {
                StopSuspendTimeout();
                startSendingAudioWrapper(group);
              } else {
                log::warn(
                        "sink is not configured.\n audio_receiver_state: {} "
                        "\naudio_sender_state: {}\n isPendingConfiguration: {}\n "
                        "Reconfiguring to {}",
                        ToString(audio_receiver_state_), ToString(audio_sender_state_),
                        group->IsPendingConfiguration(),
                        ToString(upcoming_configuration_context_type));
                group->PrintDebugState();
                SetConfigurationAndStopStreamWhenNeeded(group, upcoming_configuration_context_type);
              }
            } else {
              log::error(
                      "called in wrong state.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(),
                      ToString(upcoming_configuration_context_type));
              group->PrintDebugState();
              CancelStreamingRequest();
            }
            break;
        }
        if (IsReconfigurationTimeoutRunning(active_group_id_)) {
          StopReconfigurationTimeout(active_group_id_,
                                     bluetooth::le_audio::types::kLeAudioDirectionSource);
        }

        /* If audio_sender_state changed and monitor is enabled, send notification */
        if (audio_sender_state_ == AudioState::READY_TO_START) {
          notifyAudioLocalSource(UnicastMonitorModeStatus::STREAMING_REQUESTED);
        }
        break;
      }
      case AudioState::READY_TO_START:
        log::error(
                "called in wrong state, ignoring double start request.\n "
                "audio_receiver_state: {}\n audio_sender_state: {}\n "
                "isPendingConfiguration: {}\n Reconfiguring to {}",
                ToString(audio_receiver_state_), ToString(audio_sender_state_),
                group->IsPendingConfiguration(), ToString(upcoming_configuration_context_type));
        group->PrintDebugState();
        break;
      case AudioState::READY_TO_RELEASE:
        switch (audio_receiver_state_) {
          case AudioState::STARTED:
          case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
          case AudioState::READY_TO_START:
          case AudioState::IDLE:
          case AudioState::READY_TO_RELEASE:
            StopSuspendTimeout();
            SetAudioSenderState(AudioState::READY_TO_START);
            if (!isDynamicDirectionsEnabled(group) ||
                (group->GetActiveEnabledDirections() &
                 bluetooth::le_audio::types::kLeAudioDirectionSink)) {
              /* Stream is up just restore it */
              ConfirmLocalAudioSourceStartRequestAndUpdateConfig(group, true /* Force update */);

              LogStreamStarted(group, active_group_id_, upcoming_configuration_context_type);
            } else if (!reenableDirectionIfNeeded(
                               group, bluetooth::le_audio::types::kLeAudioDirectionSink)) {
              log::error("Cannot enable directions for group_id: {}", group->group_id_);
              CancelLocalAudioSourceStreamingRequest();
            }
            break;
          case AudioState::RELEASING:
            /* Keep waiting. After release is done, Audio Hal will be notified
             */
            break;
        }
        break;
      case AudioState::RELEASING:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
        /* Keep waiting. After release or update is done, Audio Hal will be notified */
        break;
    }
  }

  void OnSetSenderStateRelease(void) {
    SetAudioSenderState(AudioState::READY_TO_RELEASE);
  }

  void OnLocalAudioSinkSuspend() {
    log::info("active group_id: {}, IN: audio_receiver_state_: {}, audio_sender_state_: {}",
              active_group_id_, ToString(audio_receiver_state_), ToString(audio_sender_state_));
    LeAudioLogHistory::Get()->AddLogHistory(kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
                                            kLogAfSuspend + "LocalSink",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    ", s_state: " + ToString(audio_sender_state_));
    audio_dev_active_tracker_.LogAHALSuspendOperation(
            active_group_id_, bluetooth::le_audio::types::kLeAudioDirectionSink);

    if (IsInVoipCall()) {
      SetInVoipCall(false);
    }

    auto group = aseGroups_.FindById(active_group_id_);
    if (group) {
      log::info("Reseting decoding context");
      std::vector<record_track_metadata_v7> empty_tracks = {};
      audioContextTypeManager_->SetDecodingSessionMetadata(empty_tracks);
    }
    /* If the local sink direction is used, we want to monitor
     * if back channel is actually needed.
     */
    StartVbcCloseTimeout();

    /* Note: This callback is from audio hal driver.
     * Bluetooth peer is a Source for Audio Framework.
     * e.g. Peer is microphone.
     */
    switch (audio_receiver_state_) {
      case AudioState::READY_TO_START:
      case AudioState::STARTED:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
        SetAudioReceiverState(AudioState::READY_TO_RELEASE);
        break;
      case AudioState::RELEASING:
        // ensures ASEs moved to codecconfigured state and ack to MM.
        defer_sink_suspend_ack_until_stop_ = true;
        return;
      case AudioState::IDLE:
        if (audio_sender_state_ == AudioState::READY_TO_RELEASE) {
          defer_sink_suspend_ack_until_stop_ = true;
          OnAudioSuspend();
        } else {
          ackHalSuspendRequest(false);
        }
        return;
      case AudioState::READY_TO_RELEASE:
        break;
    }

    /* Last suspends group - triggers group stop */
    switch (audio_sender_state_) {
      case AudioState::IDLE:
      case AudioState::READY_TO_RELEASE:
        defer_sink_suspend_ack_until_stop_ = true;
        OnAudioSuspend();
        break;
      case AudioState::STARTED: {
        auto group = aseGroups_.FindById(active_group_id_);
        if (isDynamicDirectionsEnabled(group)) {
          groupStateMachine_->DisableStreamingDirection(
                  group, bluetooth::le_audio::types::kLeAudioDirectionSource);
        } else {
          ackHalSuspendRequest(false);
        }
        break;
      }
      default:
        ackHalSuspendRequest(false);
        break;
    }

    log::info("OUT: audio_receiver_state_: {},  audio_sender_state_: {}",
              ToString(audio_receiver_state_), ToString(audio_sender_state_));

    LeAudioLogHistory::Get()->AddLogHistory(kLogBtCallAf, active_group_id_, RawAddress::kEmpty,
                                            kLogAfSuspendConfirm + "LocalSink",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    "s_state: " + ToString(audio_sender_state_));
  }

  void notifyAudioLocalMonitor(uint8_t local_direction,
                               std::optional<UnicastMonitorModeStatus>& current_status,
                               UnicastMonitorModeStatus new_status) {
    if (current_status.has_value()) {
      log::verbose("current_status: {}, new_status: {}", ToString(current_status.value()),
                   ToString(new_status));
    }

    if (current_status != new_status) {
      log::info("{} stream monitoring status changed to: {}",
                local_direction == bluetooth::le_audio::types::kLeAudioDirectionSink ? "Sink"
                                                                                     : "Source",
                ToString(new_status));
      current_status = new_status;
      callbacks_->OnUnicastMonitorModeStatus(local_direction, new_status);
    }
  }

  void notifyAudioLocalSink(UnicastMonitorModeStatus status) {
    if (!sink_monitor_mode_) {
      log::verbose("Sink monitor not enabled");
      return;
    }
    log::verbose("Notify Sink Monitor");
    notifyAudioLocalMonitor(bluetooth::le_audio::types::kLeAudioDirectionSink,
                            sink_monitor_notified_status_, status);
  }

  void notifyAudioLocalSource(UnicastMonitorModeStatus status) {
    if (!source_monitor_mode_) {
      log::verbose("Source monitor not enabled");
      return;
    }
    log::verbose("Notify Source Monitor");
    notifyAudioLocalMonitor(bluetooth::le_audio::types::kLeAudioDirectionSource,
                            source_monitor_notified_status_, status);
  }

  void OnLocalAudioSinkResume() {
    log::info("active group_id: {} IN: audio_receiver_state_: {}, audio_sender_state_: {}",
              active_group_id_, ToString(audio_receiver_state_), ToString(audio_sender_state_));
    LeAudioLogHistory::Get()->AddLogHistory(kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
                                            kLogAfResume + "LocalSink",
                                            "r_state: " + ToString(audio_receiver_state_) +
                                                    ", s_state: " + ToString(audio_sender_state_));
    if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
        LeAudioBroadcaster::Get()->IsLeAudioBroadcastStreaming()) {
      log::info("Broadcast is streaming, cancel local sink stream request");
      CancelLocalAudioSinkStreamingRequestWithUnsupported();
      return;
    }

    /* Note: This callback is from audio hal driver.
     * Bluetooth peer is a Source for Audio Framework.
     * e.g. Peer is microphone.
     */
    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
       is_local_sink_metadata_available_ = false;
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
      if (active_group_id_ != bluetooth::groups::kGroupUnknown) {
        CancelLocalAudioSinkStreamingRequest();
      }
      return;
    }

    group->ClearReconfigStartPendingDirs(bluetooth::le_audio::types::kLeAudioDirectionSource);

    log::debug("configuration_context_type_= {}.", ToString(configuration_context_type_));
    log::debug(" is_local_sink_metadata_available_= {}.",
                               is_local_sink_metadata_available_);
    if (audio_receiver_state_ == AudioState::IDLE) {
      /* Do not reconfigure to LIVE when the configuration is GAME and there was no metadata update
       * on the decoding session, so the stream stays on the VBC path.
       */
      const bool keep_game = !is_local_sink_metadata_available_ &&
                             audio_sender_state_ == AudioState::IDLE &&
                             configuration_context_type_ == LeAudioContextType::GAME &&
                             local_metadata_context_types_.sink.test(LeAudioContextType::GAME);
      const uint8_t remote_direction =
              keep_game ? bluetooth::le_audio::types::kLeAudioDirectionSink
                        : bluetooth::le_audio::types::kLeAudioDirectionSource;
      /* We need new configuration_context_type_ to be selected before we go any
       * further.
       */
      if (!ReconfigureOrUpdateRemote(group, remote_direction)) {
        log::error("Unable to reconfigure group at this time, configuration_context_type_ = {}",
                   ToString(configuration_context_type_));
        if (group->IsReleasing()) {
          log::debug("Group is releasing, cancel streaming request and wait for release to end.");
          if (com_android_bluetooth_flags_leaudio_fix_resume_while_reconfiguration()) {
            if (audio_receiver_state_ != AudioState::RELEASING) {
              CancelLocalAudioSinkStreamingRequest();
            }
          } else {
            CancelLocalAudioSinkStreamingRequest();
          }
          return;
        }
      }
    }

    log::info("Group state: {}, targetState: {},  configuration_context_type_: {}",
              ToString(group->GetState()), ToString(group->GetTargetState()),
              ToString(configuration_context_type_));

    /* Group should not be resumed if:
     * - configured context type is not allowed
     * - updated metadata contains only not allowed context types
     */
    if (!group->GetAllowedContextMask(bluetooth::le_audio::types::kLeAudioDirectionSource)
                 .test_all(local_metadata_context_types_.sink) ||
        !group->GetAllowedContextMask(bluetooth::le_audio::types::kLeAudioDirectionSource)
                 .test(configuration_context_type_)) {
      log::warn(
              "Block sink resume request context types: {} vs allowed context mask: {}, "
              "configured: {}",
              ToString(local_metadata_context_types_.sink),
              ToString(group->GetAllowedContextMask(
                      bluetooth::le_audio::types::kLeAudioDirectionSource)),
              ToString(configuration_context_type_));
      if (!com_android_bluetooth_flags_leaudio_fix_resume_while_reconfiguration() ||
          audio_receiver_state_ != AudioState::RELEASING) {
        CancelLocalAudioSinkStreamingRequestWithUnsupported();
      }
      return;
    }

    bool isCapPts =
            bluetooth::os::GetSystemPropertyBool("persist.bluetooth.leaudio.cap.pts", false);
    /* Check if the device resume is allowed */
    if (!group->HasCodecConfigurationForDirection(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSource) &&
        !isCapPts) {
      log::error("invalid resume request for context type: {}",
                 ToString(configuration_context_type_));
      /* If lack of context type is an internal issue, let's don't report it as a remote issue
      if (audioContextTypeManager_->IsAnyMetadataSet(
                  bluetooth::le_audio::types::kLeAudioDirectionSink)) {
        handleInvalidContextTypeResumeRequest(group, configuration_context_type_);
      } else {
        log::warn("Audio HAL did not set metadata for local sink {}", audio_receiver_state_);
      }
      if (com_android_bluetooth_flags_leaudio_fix_resume_while_reconfiguration()) {
        if (audio_receiver_state_ != AudioState::RELEASING) {
          CancelLocalAudioSinkStreamingRequest();
        }
      } else {
        CancelLocalAudioSinkStreamingRequest();
      }
      */
      if (!com_android_bluetooth_flags_leaudio_fix_resume_while_reconfiguration() ||
          audio_receiver_state_ != AudioState::RELEASING) {
        CancelLocalAudioSinkStreamingRequestWithUnsupported();
      }
      return;
    }

    log::debug(
            "active_group_id: {}\n audio_receiver_state: {}\n audio_sender_state: "
            "{}\n configuration_context_type_: {}\n group {}\n",
            active_group_id_, audio_receiver_state_, audio_sender_state_,
            ToString(configuration_context_type_), group ? " exist " : " does not exist ");

    log::debug("After reconfig, updated configuration_context_type_= {}.",
               ToString(configuration_context_type_));

    switch (audio_receiver_state_) {
      case AudioState::STARTED:
      case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
        ConfirmLocalAudioSinkStreamingRequest(false);
        break;
      case AudioState::IDLE: {
        switch (audio_sender_state_) {
          case AudioState::IDLE:
            /* Let's set it before the OnAudioResume() as it is important in case group is already
             * in QoS Configured state so the state machine can get enabled directions correctly.
             */
            SetAudioReceiverState(AudioState::READY_TO_START);
            if (!OnAudioResume(group, bluetooth::le_audio::types::kLeAudioDirectionSink)) {
              CancelLocalAudioSinkStreamingRequest();
            }
            break;
          case AudioState::READY_TO_START:
            SetAudioReceiverState(AudioState::READY_TO_START);
            if (!group->IsDirectionAvailableForConfiguration(
                        configuration_context_type_,
                        bluetooth::le_audio::types::kLeAudioDirectionSource)) {
              log::warn(
                      "source is not configured.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(), ToString(configuration_context_type_));
              group->PrintDebugState();
              SetConfigurationAndStopStreamWhenNeeded(group, configuration_context_type_);
            }
            break;
          case AudioState::STARTED:
          case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
            SetAudioReceiverState(AudioState::READY_TO_START);
            /* If signalling part is completed trigger start receiving audio
             * here, otherwise it'll be called on group streaming state callback
             */
            if (group->GetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
              if (group->IsDirectionAvailableForConfiguration(
                          configuration_context_type_,
                          bluetooth::le_audio::types::kLeAudioDirectionSource)) {
                startReceivingAudioWrapper(group);
              } else {
                log::warn(
                        "source is not configured.\n audio_receiver_state: {} "
                        "\naudio_sender_state: {}\n isPendingConfiguration: {}\n "
                        "Reconfiguring to {}",
                        ToString(audio_receiver_state_), ToString(audio_sender_state_),
                        group->IsPendingConfiguration(), ToString(configuration_context_type_));
                group->PrintDebugState();
                SetConfigurationAndStopStreamWhenNeeded(group, configuration_context_type_);
              }
            } else {
              log::error(
                      "called in wrong state.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(), ToString(configuration_context_type_));
              group->PrintDebugState();
              CancelStreamingRequest();
            }
            break;
          case AudioState::RELEASING:
            /* Group is reconfiguring, reassing state and wait for
             * the stream to be configured
             */
            SetAudioReceiverState(audio_sender_state_);
            break;
          case AudioState::READY_TO_RELEASE:
            /* If the other direction is streaming we can start receiving audio
             */
            SetAudioReceiverState(AudioState::READY_TO_START);

            if (group->GetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
              if (group->IsDirectionAvailableForConfiguration(
                          configuration_context_type_,
                          bluetooth::le_audio::types::kLeAudioDirectionSource)) {
                StopSuspendTimeout();
                startReceivingAudioWrapper(group);
              } else {
                log::warn(
                        "source is not configured.\n audio_receiver_state: {} "
                        "\naudio_sender_state: {}\n isPendingConfiguration: {}\n "
                        "Reconfiguring to {}",
                        ToString(audio_receiver_state_), ToString(audio_sender_state_),
                        group->IsPendingConfiguration(), ToString(configuration_context_type_));
                group->PrintDebugState();
                SetConfigurationAndStopStreamWhenNeeded(group, configuration_context_type_);
              }
            } else {
              log::error(
                      "called in wrong state.\n audio_receiver_state: {} "
                      "\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                      ToString(audio_receiver_state_), ToString(audio_sender_state_),
                      group->IsPendingConfiguration(), ToString(configuration_context_type_));
              group->PrintDebugState();
              CancelStreamingRequest();
            }
            break;
        }
        if (IsReconfigurationTimeoutRunning(active_group_id_)) {
          StopReconfigurationTimeout(active_group_id_,
                                     bluetooth::le_audio::types::kLeAudioDirectionSink);
        }

        /* If audio_receiver_state changed and monitor is enabled, send notification */
        if (audio_receiver_state_ == AudioState::READY_TO_START) {
          notifyAudioLocalSink(UnicastMonitorModeStatus::STREAMING_REQUESTED);
        }
        break;
      }
      case AudioState::READY_TO_START:
        log::error(
                "Double resume request, just ignore it..\n audio_receiver_state: "
                "{}\naudio_sender_state: {}\n isPendingConfiguration: {}\n Reconfiguring to {}",
                ToString(audio_receiver_state_), ToString(audio_sender_state_),
                group->IsPendingConfiguration(), ToString(configuration_context_type_));
        group->PrintDebugState();
        break;
      case AudioState::READY_TO_RELEASE:
        switch (audio_sender_state_) {
          case AudioState::STARTED:
          case AudioState::ISO_PARAMETER_UPDATE_TRANSITION:
          case AudioState::IDLE:
          case AudioState::READY_TO_START:
          case AudioState::READY_TO_RELEASE:
            SetAudioReceiverState(AudioState::READY_TO_START);
            StopSuspendTimeout();
            if (!isDynamicDirectionsEnabled(group) ||
                (group->GetActiveEnabledDirections() &
                 bluetooth::le_audio::types::kLeAudioDirectionSource)) {
              /* Stream is up just restore it */
              ConfirmLocalAudioSinkStartRequestAndUpdateConfig(group, true /* force_update */);
            } else if (!reenableDirectionIfNeeded(
                               group, bluetooth::le_audio::types::kLeAudioDirectionSource)) {
              log::error("Cannot enable directions for group_id: {}", group->group_id_);
              CancelLocalAudioSinkStreamingRequest();
            }
            break;
          case AudioState::RELEASING:
            /* Wait until releasing is completed */
            break;
        }

        break;
      case AudioState::RELEASING:
        /* Wait until releasing is completed */
        break;
    }
    is_local_sink_metadata_available_ = false;
  }

  /* Chooses a single context type to use as a key for selecting a single
   * audio set configuration. Contexts used for the metadata can be different
   * than this, but it's reasonable to select a configuration context from
   * the metadata context types.
   */
  LeAudioContextType ChooseConfigurationContextType(
          const AudioContexts& available_remote_contexts) {
    log::verbose("Got contexts={} in config_context={}",
                 bluetooth::common::ToString(available_remote_contexts),
                 bluetooth::common::ToString(configuration_context_type_));

    if (IsInCall()) {
      log::verbose("In Call preference used.");
      return LeAudioContextType::CONVERSATIONAL;
    }

    /* Mini policy - always prioritize sink+source configurations so that we are
     * sure that for a mixed content we enable all the needed directions.
     */
    if (available_remote_contexts.any()) {
      LeAudioContextType context_priority_list[] = {
              /* Highest priority first */
              LeAudioContextType::CONVERSATIONAL, LeAudioContextType::RINGTONE,
              LeAudioContextType::LIVE,           LeAudioContextType::VOICEASSISTANTS,
              LeAudioContextType::GAME,           LeAudioContextType::MEDIA,
              LeAudioContextType::EMERGENCYALARM, LeAudioContextType::ALERTS,
              LeAudioContextType::INSTRUCTIONAL,  LeAudioContextType::NOTIFICATIONS,
              LeAudioContextType::SOUNDEFFECTS,
      };
      for (auto ct : context_priority_list) {
        if (available_remote_contexts.test(ct)) {
          log::verbose("Selecting configuration context type: {}", ToString(ct));
          return ct;
        }
      }
    }

    /* Use BAP mandated UNSPECIFIED only if we don't have any other valid
     * configuration
     */
    auto fallback_config = LeAudioContextType::UNSPECIFIED;
    if (configuration_context_type_ != LeAudioContextType::UNINITIALIZED) {
      fallback_config = configuration_context_type_;
    }

    log::verbose("Selecting configuration context type: {}", ToString(fallback_config));
    return fallback_config;
  }

  bool SetConfigurationAndStopStreamWhenNeeded(LeAudioDeviceGroup* group,
                                               LeAudioContextType new_context_type) {
    auto previous_context_type = configuration_context_type_;

    auto reconfig_result = UpdateConfigAndCheckIfReconfigurationIsNeeded(group, new_context_type);
    log::info("group_id {}, previous_context {} context type {} ({}), {}", group->group_id_,
              ToString(previous_context_type), ToString(new_context_type),
              ToString(new_context_type), ToString(reconfig_result));
    if (reconfig_result == AudioReconfigurationResult::RECONFIGURATION_NOT_NEEDED) {
      return false;
    }

    if (reconfig_result == AudioReconfigurationResult::RECONFIGURATION_NOT_POSSIBLE) {
      return false;
    }

    if (group->GetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING &&
        group->GetTargetState() != AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      log::debug("Group is not streaming and target state is not streaming");
      return false;
    }

    StopSuspendTimeout();
    /* If group suspend is scheduled, cancel as we are stopping it anyway */

    /* Need to reconfigure stream. At this point pre_configuration_context_type shall be set */

    initReconfiguration(group, previous_context_type, new_context_type);
    return true;
  }

  void OnLocalAudioSourceMetadataUpdate(
          const std::vector<struct playback_track_metadata_v7>& source_metadata, DsaMode dsa_mode) {
    /* Set the remote sink metadata context from the playback tracks metadata */
    log::debug("Current local_metadata_context_types_.source= {}",
                                   ToString(local_metadata_context_types_.source));
    if (local_metadata_context_types_.source !=
                               GetAudioContextsFromSourceMetadata(source_metadata)) {
       log::debug("Change of metadata received before resume");
       local_metadata_context_types_.source = GetAudioContextsFromSourceMetadata(source_metadata);
       is_src_metadata_updated_before_resume_ = true;
    }

    log::debug("local_metadata_context_types_.source= {}",
               ToString(local_metadata_context_types_.source));
    log::debug("local_metadata_context_types_.sink= {}",
               ToString(local_metadata_context_types_.sink));
    log::debug("defer_notify_inactive_until_stop_: {}", defer_notify_inactive_until_stop_);

    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      log::warn("cannot start streaming if no active group set");
      return;
    } else if (defer_notify_inactive_until_stop_) {
      log::warn("cannot start streaming as active group is de-activating");
      return;
    }

    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
      return;
    }

    audioContextTypeManager_->SetEncodingSessionMetadata(source_metadata);

    log::info(
            "group_id {} state={}, target_state={}, audio_receiver_state_: {}, "
            "audio_sender_state_: {}, dsa_mode: {}",
            group->group_id_, ToString(group->GetState()), ToString(group->GetTargetState()),
            ToString(audio_receiver_state_), ToString(audio_sender_state_),
            static_cast<int>(dsa_mode));

    log::debug("check track_in_call_update_= {}", track_in_call_update_);
    //Assuming BT-App updates to BT-Stack before UpdateMetadata from BT-HAL
    //during use-case switch to Call.
    if (IsInCall() && track_in_call_update_ != 0) {
      if (local_metadata_context_types_.source.test(LeAudioContextType::CONVERSATIONAL) ||
          local_metadata_context_types_.source.test(LeAudioContextType::RINGTONE)) {
        track_in_call_update_ |= IN_CALL_UPDATE_METADATA_FROM_BT_HAL;
        log::debug("set track_in_call_update_= {}", track_in_call_update_);
      }

      log::debug("check track_in_call_update_= {}, defer_reconfig_complete_update_: {}",
                 track_in_call_update_, defer_reconfig_complete_update_);

      if (track_in_call_update_ == IN_CALL_UPDATE_FROM_BT_APP_AND_BT_HAL &&
          defer_reconfig_complete_update_) {
        log::warn("Both BT App and UpdateMetadata received for call,"
                  " send reconfigurationComplete to BT HAL");
        reconfigurationComplete();
      } else {
        log::warn("Both BT App and UpdateMetadata received for call b2b,"
                  " Don't send reconfigurationComplete to BT HAL now");
      }
    }

    /* If current context is GAME or LIVE, update local metadata should clean decode metadata
       if receiver state is IDLE and there is no configuration pending
    */
    if (audio_receiver_state_ == AudioState::IDLE &&
        (configuration_context_type_ == LeAudioContextType::LIVE ||
         configuration_context_type_ == LeAudioContextType::GAME) &&
        (local_metadata_context_types_.sink.test(LeAudioContextType::LIVE) ||
         local_metadata_context_types_.sink.test(LeAudioContextType::GAME)) &&
        !group->IsPendingConfiguration() &&
        !group->IsSuspendedForReconfiguration()) {
      log::info("Clearing stale LIVE/GAME decoding context: receiver IDLE, not reconfiguring");
      local_metadata_context_types_.sink.clear();
      audioContextTypeManager_->SetDecodingSessionMetadata({});
    }

    if (IsReconfigurationTimeoutRunning(group->group_id_)) {
      log::info("Skip it as group is reconfiguring");

      if (!com_android_bluetooth_flags_leaudio_improve_configuration_caching()) {
        auto [new_context_type, _] = audioContextTypeManager_->GetAudioContextsForTheGroup(
                group, get_remote_directions_for_context_type_manager(
                               bluetooth::le_audio::types::kLeAudioDirectionSink));
        group->InvalidateCachedConfigurations(new_context_type);
        return;
      }

      auto current_config = group->GetCachedConfiguration(group->GetConfigurationContextType());
      if (!current_config) {
        /* Nothing to do, return */
        return;
      }
      /* If current configuration is still cached, check if it does not need to be flushed so Audio
       * HAL can provide new one. This is needed e.g. when Audio HAL decides to change number of
       * directions for specific context type.*/

      auto [sink, source] = current_config->getDirections();
      bool is_bidirectional = sink && source;
      log::verbose("configuration_context_type_: {}, is bidirectional {}",
                   ToString(configuration_context_type_), is_bidirectional);

      auto [new_context_type, new_expected_metadata] =
              audioContextTypeManager_->GetAudioContextsForTheGroup(
                      group, get_remote_directions_for_context_type_manager(
                                     bluetooth::le_audio::types::kLeAudioDirectionSink));

      bool is_new_bidirectional =
              new_expected_metadata.sink.any() && new_expected_metadata.source.any();

      log::verbose("new_context_type: {}, is bidirectional {}", ToString(new_context_type),
                   is_new_bidirectional);

      if (configuration_context_type_ == new_context_type &&
          is_bidirectional != is_new_bidirectional) {
        log::info("Clearing cache for {} which is changing from {} to {} directional",
                  ToString(new_context_type), is_bidirectional ? "bi" : "uni",
                  is_new_bidirectional ? "bi" : "uni");
        group->InvalidateCachedConfigurations(new_context_type);
      }

      return;
    }

    StopVbcCloseTimeout();

    group->dsa_.mode = dsa_mode;

    if (com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization() &&
        audioContextTypeManager_->IsInVoiceAssistant()) {
      /* The AudioContextTypeManager copies VOICEASSISTANTS to the other direction */
      auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
              group, get_remote_directions_for_context_type_manager(
                             bluetooth::le_audio::types::kLeAudioDirectionSink));
      UpdateSinkLocalMetadataContextTypes(config.second.source);
    }

    /* allow reconfigure only if the new source context is bi-directional
       (or) not in suspended for reconfiguration (or) receiver state is idle
       to avoid the additional reconfigurations.
    */
    if (local_metadata_context_types_.sink.test(LeAudioContextType::LIVE) &&
        !local_metadata_context_types_.source.test(LeAudioContextType::LIVE) &&
        !local_metadata_context_types_.source.test(LeAudioContextType::CONVERSATIONAL) &&
        !local_metadata_context_types_.source.test(LeAudioContextType::GAME)) {
      log::warn("Skip ReconfigureOrUpdateRemote to LIVE, source context is non-bidirectional: {}",
                ToString(local_metadata_context_types_.source));
    } else if ((local_metadata_context_types_.source.test(LeAudioContextType::MEDIA) &&
         configuration_context_type_ == LeAudioContextType::LIVE) &&
        (group->IsPendingConfiguration() || group->IsSuspendedForReconfiguration() ||
         group->IsReconfigStartPendingDir(bluetooth::le_audio::types::kLeAudioDirectionSink))) {
      log::warn(" Skip ReconfigureOrUpdateRemote as reconfig start pending for Source.");
    } else {
      ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSink);
    }
  }

  void OnLocalAudioSinkMetadataUpdate(const std::vector<record_track_metadata_v7>& sink_metadata) {
    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      log::warn(", cannot start streaming if no active group set");
      return;
    } else if (defer_notify_inactive_until_stop_) {
      log::warn(", cannot start streaming as active group is de-activating");
      return;
    }

    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
      return;
    }

    is_local_sink_metadata_available_ = true;

    audioContextTypeManager_->SetDecodingSessionMetadata(sink_metadata);

    /* Set remote source metadata context from the recording tracks metadata */
    auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(
                           bluetooth::le_audio::types::kLeAudioDirectionSource));
    // Note in the config we are having remote directions, this is why it is oposite.
    local_metadata_context_types_.sink = config.second.source;

    log::debug("local_metadata_context_types_.source= {}",
               ToString(local_metadata_context_types_.source));
    log::debug("local_metadata_context_types_.sink= {}",
               ToString(local_metadata_context_types_.sink));
    log::debug("defer_notify_inactive_until_stop_: {}", defer_notify_inactive_until_stop_);

    log::info(
            "group_id {} state={}, target_state={}, audio_receiver_state_: {}, "
            "audio_sender_state_: {}",
            group->group_id_, ToString(group->GetState()), ToString(group->GetTargetState()),
            ToString(audio_receiver_state_), ToString(audio_sender_state_));

    if (IsReconfigurationTimeoutRunning(group->group_id_)) {
      log::info("Skip it as group is reconfiguring");
      return;
    }

    if (com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization() &&
        audioContextTypeManager_->IsInVoiceAssistant()) {
      /* The AudioContextTypeManager copies VOICEASSISTANTS to the other direction */
      UpdateSourceLocalMetadataContextTypes(config.second.sink);
    }

    /* Reconfigure or update only if the stream is already started
     * otherwise wait for the local sink to resume.
     */
    if (audio_receiver_state_ == AudioState::STARTED) {
      ReconfigureOrUpdateRemote(group, bluetooth::le_audio::types::kLeAudioDirectionSource);
    } else if (audio_receiver_state_ == AudioState::IDLE) {

      if (sink_metadata.empty()) {
        audio_hal_check_completed_ = true;
        audio_hal_is_capable_to_send_empty_metadata_ = true;
        return;
      }

      if (!audio_hal_check_completed_) {
        StartVbcCloseTimeout(true);
        audio_hal_check_completed_ = true;
        return;
      }

      if (!audio_hal_is_capable_to_send_empty_metadata_) {
        StartVbcCloseTimeout();
      }
    }
  }

  bool ReconfigureOrUpdateRemoteForPTS(LeAudioDeviceGroup* group, int /*remote_direction*/) {
    log::info("{}", group->group_id_);
    // Use common audio stream contexts exposed by the PTS
    auto override_contexts = AudioContexts(0xFFFF);
    for (auto device = group->GetFirstDevice(); device != nullptr;
         device = group->GetNextDevice(device)) {
      override_contexts &= device->GetAvailableContexts();
    }
    if (override_contexts.value() == 0xFFFF) {
      override_contexts = AudioContexts(LeAudioContextType::UNSPECIFIED);
    }
    log::warn("Overriding local_metadata_context_types_: {} with: {}",
              local_metadata_context_types_.source.to_string(), override_contexts.to_string());

    /* Choose the right configuration context */
    auto new_configuration_context = ChooseConfigurationContextType(override_contexts);

    log::info("new_configuration_context= {}.", ToString(new_configuration_context));
    BidirectionalPair<AudioContexts> remote_contexts = {.sink = override_contexts,
                                                        .source = override_contexts};
    return GroupStream(group, new_configuration_context, remote_contexts);
  }

  /* Return true if stream is started */
  bool ReconfigureOrUpdateRemote(LeAudioDeviceGroup* group, int remote_direction) {
    if (stack_config_get_interface()->get_pts_force_le_audio_multiple_contexts_metadata()) {
      return ReconfigureOrUpdateRemoteForPTS(group, remote_direction);
    }

    /* When the local sink and source update their metadata, we need to come up
     * with a coherent set of contexts for either one or both directions,
     * especially when bidirectional scenarios can be triggered be either sink
     * or source metadata update event.
     */
    auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
            group, get_remote_directions_for_context_type_manager(remote_direction));
    LeAudioContextType new_config_context = config.first;
    BidirectionalPair<AudioContexts> remote_metadata = config.second;

    /* For the following contexts we don't actually need HQ audio:
     * LeAudioContextType::NOTIFICATIONS
     * LeAudioContextType::SOUNDEFFECTS
     * LeAudioContextType::INSTRUCTIONAL
     * LeAudioContextType::ALERTS
     * LeAudioContextType::EMERGENCYALARM
     * LeAudioContextType::UNSPECIFIED
     * These carry no real audio content on their own, so resolving to one of
     * them (e.g. a brief pause reporting SOUNDEFFECTS) should never tear down
     * an already-streaming group only to rebuild it once real content resumes.
     */
    auto no_reconfigure_contexts =
            LeAudioContextType::NOTIFICATIONS | LeAudioContextType::SOUNDEFFECTS |
            LeAudioContextType::INSTRUCTIONAL | LeAudioContextType::ALERTS |
            LeAudioContextType::EMERGENCYALARM | LeAudioContextType::UNSPECIFIED;

    if (!remote_metadata.sink.any() && !remote_metadata.source.any()) {
      log::warn("No valid metadata to update or reconfigure to");
      /* Some earbuds, once synced to a broadcast, update their available audio
       * context to no longer allow MEDIA/GAME. With GAME not allowed on the
       * group, the context resolution above yields no valid metadata, so the
       * stack can neither reconfigure the unicast group to GAME nor deliver the
       * GAME metadata update to the upper layer (Java) on the normal path.
       *
       * In that case, while a broadcast is streaming, explicitly notify the
       * upper layer of the GAME context here so it marks the broadcast device
       * inactive and the Audio Framework stops sending BIS frames before the
       * unicast (VBC) stream is brought up. Otherwise BIS and CIS frames overlap
       * and the controller crashes on a frame-length mismatch. Notify once on
       * the edge. */
      if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
          LeAudioBroadcaster::Get()->IsLeAudioBroadcastStreaming() &&
          new_config_context == LeAudioContextType::GAME) {
        if (!game_broadcast_inactive_notified_) {
          game_broadcast_inactive_notified_ = true;
          log::info(
                  "GAME not allowed while synced to broadcast, notify upper layer "
                  "to set broadcast inactive");
          callbacks_->OnMetadataUpdate(LeAudioContextToIntContent(LeAudioContextType::GAME));
        }
      } else {
        game_broadcast_inactive_notified_ = false;
      }
      /* Avoid reconfiguring to MEDIA while a broadcast is active and the unicast
      * group is streaming. Reconfiguring during an active broadcast can disrupt
      * playback. GAME context is exempt because it requires low-latency unicast
      * and takes priority over broadcast. */
      if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
          LeAudioBroadcaster::Get()->IsLeAudioBroadcastActive() &&
          group->IsStreaming() && !group->IsReleasingOrIdle() &&
          configuration_context_type_ != LeAudioContextType::GAME &&
          new_config_context == LeAudioContextType::MEDIA) {
        log::info(
                "Broadcast is active, current configuration context is {}. "
                "Not reconfig to {} right now.",
                ToString(configuration_context_type_), ToString(new_config_context));
        /* Keep the current context to prevent unnecessary reconfiguration. */
        new_config_context = configuration_context_type_;
      }
      if (group->IsStreaming() && !group->IsReleasingOrIdle() &&
          no_reconfigure_contexts.test(new_config_context) &&
          configuration_context_type_ != LeAudioContextType::UNINITIALIZED &&
          configuration_context_type_ != LeAudioContextType::UNSPECIFIED) {
        log::info(
                "No valid metadata for low-value context {} while streaming {}. Staying with "
                "the existing configuration context instead of tearing down the stream.",
                ToString(new_config_context), ToString(configuration_context_type_));
        return false;
      }
      if (group->IsStreaming() && (new_config_context > LeAudioContextType::UNSPECIFIED) &&
          (new_config_context != configuration_context_type_)) {
        log::warn(" Stop the stream to group_id: {} and reconfigure from {} ->  {}",
                  group->group_id_, ToString(configuration_context_type_),
                  ToString(new_config_context));
        /* Symmetric to the GAME-entry notify above: some earbuds drop MEDIA/GAME
         * from their advertised context once synced to a broadcast, so
         * remote_metadata is empty here too when GAME ends. Without this, the
         * upper layer (Java) never learns of the MEDIA transition and never
         * restores the broadcast active device with the Audio Framework, leaving
         * the broadcast permanently stuck on unicast. */
        if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
            configuration_context_type_ == LeAudioContextType::GAME &&
            new_config_context == LeAudioContextType::MEDIA) {
          game_broadcast_inactive_notified_ = false;
          callbacks_->OnMetadataUpdate(LeAudioContextToIntContent(LeAudioContextType::MEDIA));
        }
        initReconfiguration(group, configuration_context_type_, new_config_context);
        setConfigurationContextType(new_config_context);
      }
      return false;
    }

    auto config_context_candids = get_bidirectional(remote_metadata);

    if (group->IsStreaming() && !group->IsReleasingOrIdle() && config_context_candids.any() &&
        (config_context_candids & ~no_reconfigure_contexts).none() &&
        (configuration_context_type_ != LeAudioContextType::UNINITIALIZED) &&
        (configuration_context_type_ != LeAudioContextType::UNSPECIFIED) &&
        group->IsDirectionAvailableForConfiguration(
                configuration_context_type_, bluetooth::le_audio::types::kLeAudioDirectionSink)) {
      log::info(
              "There is no need to reconfigure for the {} events, "
              "staying with the existing configuration context of {}",
              ToString(new_config_context), ToString(configuration_context_type_));
      new_config_context = configuration_context_type_;

      return UpdateMetadata(group, remote_metadata);
    }

    /* Do not configure the Voiceback channel if it is already configured.
     * WARNING: This eliminates additional reconfigurations but can
     * lead to unsatisfying audio quality when that direction was
     * already configured with a lower quality.
     */
    if (remote_direction == bluetooth::le_audio::types::kLeAudioDirectionSource) {
      const auto has_audio_source_configured =
              group->IsDirectionAvailableForConfiguration(
                      configuration_context_type_,
                      bluetooth::le_audio::types::kLeAudioDirectionSource) &&
              (group->GetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING);
      const auto new_context_requires_source = group->IsDirectionAvailableForConfiguration(
              new_config_context, bluetooth::le_audio::types::kLeAudioDirectionSource);
      // Avoid reconfiguring the source direction if both current and new contexts
      // require it (e.g. Call <-> Voice Assistant). If the new context does not
      // require it (e.g. Media), we must proceed with reconfiguration to release it.
      if (has_audio_source_configured && new_context_requires_source) {
        log::info(
                "Audio source is already available in the current configuration "
                "context in {}. Not switching to {} right now.",
                ToString(configuration_context_type_), ToString(new_config_context));
        new_config_context = configuration_context_type_;
      }
    }
    if (LeAudioBroadcaster::IsLeAudioBroadcasterRunning() &&
        LeAudioBroadcaster::Get()->IsLeAudioBroadcastActive() &&
        group->IsStreaming() && !group->IsReleasingOrIdle() &&
        configuration_context_type_ != LeAudioContextType::GAME &&
        new_config_context == LeAudioContextType::MEDIA) {
      log::info(
              "Broadcast is active, current configuration context is {}. "
              "Not reconfig to {} right now.",
              ToString(configuration_context_type_), ToString(new_config_context));
      new_config_context = configuration_context_type_;
    }
    return ReconfigureOrUpdateMetadata(group, new_config_context, remote_metadata);
  }

  bool DsaReconfigureNeeded(LeAudioDeviceGroup* group, LeAudioContextType context) {
    // Reconfigure if DSA mode changed for media streaming
    if (context != bluetooth::le_audio::types::LeAudioContextType::MEDIA) {
      return false;
    }

    if (group->dsa_.mode != DsaMode::ISO_SW && group->dsa_.mode != DsaMode::ISO_HW) {
      return false;
    }

    if (group->dsa_.active) {
      return false;
    }

    log::info("DSA mode {} requested but not active", group->dsa_.mode);
    return true;
  }

  bool UpdateMetadata(LeAudioDeviceGroup* group,
                      const BidirectionalPair<AudioContexts>& remote_contexts) {
    if (!group->IsStreaming()) {
      log::error("group_id: {} is not streaming.", group->group_id_);
      return false;
    }

    auto unspecified = AudioContexts(LeAudioContextType::UNSPECIFIED);
    auto uninitialized = AudioContexts();
    auto bidirectional_contexts = get_bidirectional(remote_contexts);
    if ((bidirectional_contexts == unspecified || bidirectional_contexts == uninitialized) &&
        !audioContextTypeManager_->IsAnyMetadataSet()) {
      log::info("group_id: {} Skip updating the metadata to sink={}, source={}", group->group_id_,
                ToString(remote_contexts.sink), ToString(remote_contexts.source));
      return true;
    }

    log::info("group_id: {} Updating the metadata to sink={}, source={}", group->group_id_,
              ToString(remote_contexts.sink), ToString(remote_contexts.source));

    LeAudioLogHistory::Get()->AddLogHistory(kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
                                            kLogAfMetadataUpdate + "Updating...",
                                            "Sink: " + ToString(remote_contexts.sink) +
                                                    "Source: " + ToString(remote_contexts.source));

    return GroupStream(group, configuration_context_type_, remote_contexts);
  }

  /* Return true if stream is started */
  bool ReconfigureOrUpdateMetadata(LeAudioDeviceGroup* group,
                                   LeAudioContextType new_configuration_context,
                                   const BidirectionalPair<AudioContexts>& remote_contexts) {
    bool is_dsa_reconfig_needed = DsaReconfigureNeeded(group, new_configuration_context);
    bool is_configuration_changed = (new_configuration_context != configuration_context_type_);
    /* Check if directional configuration has changed. E.g. for GAME we might switch from uni
     * direction to bidirection */
    bool const has_sink_ase_config = group->IsDirectionAvailableForConfiguration(
            new_configuration_context, bluetooth::le_audio::types::kLeAudioDirectionSink);
    bool const has_source_ase_config = group->IsDirectionAvailableForConfiguration(
            new_configuration_context, bluetooth::le_audio::types::kLeAudioDirectionSource);

    /* Check if for any direction, the configuration list mismatches the latest metadata on that
     * direction */
    auto const is_missing_sink_ase_config = remote_contexts.sink.any() && !has_sink_ase_config;
    auto const is_missing_source_ase_config =
            remote_contexts.source.any() && !has_source_ase_config;

    auto const is_missing_sink_ase_context = remote_contexts.sink.none() && has_sink_ase_config;
    auto const is_missing_source_ase_context =
            remote_contexts.source.none() && has_source_ase_config;

    bool direction_misalignment = is_missing_sink_ase_config || is_missing_source_ase_config ||
                                  is_missing_sink_ase_context || is_missing_source_ase_context;

    is_configuration_changed = is_configuration_changed || direction_misalignment;

    // Clear DSA configuration cache when DSA mode has changed
    if ((!com_android_bluetooth_flags_leaudio_improve_configuration_caching() &&
         is_configuration_changed) ||
        (com_android_bluetooth_flags_leaudio_improve_configuration_caching() &&
         direction_misalignment) ||
        is_dsa_reconfig_needed) {
      group->InvalidateCachedConfigurations(new_configuration_context);
    }

    log::info("group_id: {}, is_configuration_changed: {}, is_dsa_reconfig_needed: {}",
              group->group_id_, is_configuration_changed, is_dsa_reconfig_needed);

    if (is_configuration_changed || is_dsa_reconfig_needed) {
      log::info("Checking whether to change configuration context from {} to {}",
                ToString(configuration_context_type_), ToString(new_configuration_context));

      LeAudioLogHistory::Get()->AddLogHistory(
              kLogAfCallBt, active_group_id_, RawAddress::kEmpty,
              kLogAfMetadataUpdate + "Reconfigure",
              ToString(configuration_context_type_) + "->" + ToString(new_configuration_context));
      auto is_stopping = SetConfigurationAndStopStreamWhenNeeded(group, new_configuration_context);
      if (is_stopping) {
        return false;
      }
    }

    if (group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING) {
      log::info("The {} configuration did not change", ToString(configuration_context_type_));
      return UpdateMetadata(group, remote_contexts);
    }
    return false;
  }

  static void OnGattReadRspStatic(tCONN_ID conn_id, tGATT_STATUS status, uint16_t hdl, uint16_t len,
                                  uint8_t* value, void* data) {
    if (!instance) {
      return;
    }

    LeAudioDevice* leAudioDevice = instance->leAudioDevices_.FindByConnId(conn_id);

    if (status == GATT_SUCCESS) {
      instance->LeAudioCharValueHandle(conn_id, hdl, len, value);
    } else if (status == GATT_DATABASE_OUT_OF_SYNC) {
      instance->ClearDeviceInformationAndStartSearch(leAudioDevice);
      return;
    } else {
      log::error("Failed to read attribute, hdl: 0x{:04x}, status: 0x{:02x}", hdl,
                 static_cast<int>(status));
      return;
    }

    /* We use data to keep notify connected flag. */
    if (data && !!PTR_TO_INT(data)) {
      leAudioDevice->notify_connected_after_read_ = false;

      /* Update handles, PACs and ASEs when all is read.*/
      btif_storage_leaudio_update_handles_bin(leAudioDevice->address_);
      btif_storage_leaudio_update_pacs_bin(leAudioDevice->address_);
      btif_storage_leaudio_update_ase_bin(leAudioDevice->address_);

      if (leAudioDevice->audio_locations_.sink) {
        btif_storage_set_leaudio_sink_audio_location(
                leAudioDevice->address_, leAudioDevice->audio_locations_.sink->value.to_ulong());
      }
      if (leAudioDevice->audio_locations_.source) {
        btif_storage_set_leaudio_source_audio_location(
                leAudioDevice->address_, leAudioDevice->audio_locations_.source->value.to_ulong());
      }

      if (com_android_bluetooth_flags_leaudio_fast_enable_support() &&
          leAudioDevice->ascs_feature_hdls_.val_hdl != 0) {
        btif_storage_set_leaudio_ascs_feature_flags(leAudioDevice->address_,
                                                    leAudioDevice->ascs_feature_flags_);
      }

      instance->connectionReady(leAudioDevice);
    }
  }

  void HandleMultiReadQuirkTimer(int group_id) {
    log::info("group_id {}", group_id);

    // Flag all companion devices in the same group
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::info("Group not found for group id: {}", group_id);
      return;
    }

    log::warn(
            "LeAudio multi-read failed/timed out on group_id {}. Flagging quirk and disconnecting.",
            group_id);

    auto* dev = group->GetFirstDevice();
    while (dev) {
      btif_storage_set_gatt_multi_read_broken(dev->address_);
      if (dev->GetConnectionState() != DeviceConnectState::DISCONNECTED) {
        log::warn("Disconnecting  device {}", dev->address_);
        DisconnectDevice(dev, true, true);
      }
      dev = group->GetNextDevice(dev);
    }
  }

  static void OnGattReadMultiRspStatic(tCONN_ID conn_id, tGATT_STATUS status,
                                       tBTA_GATTC_MULTI& handles, uint16_t total_len,
                                       uint8_t* value, void* data) {
    if (!instance) {
      return;
    }

    LeAudioDevice* leAudioDevice = instance->leAudioDevices_.FindByConnId(conn_id);
    if (!leAudioDevice) {
      log::error("Device not found for conn_id: 0x{:04x}", conn_id);
      return;
    }

    if (alarm_is_scheduled(instance->multi_read_quirk_timer_)) {
      log::info("Multiread supported - cancel quirk timer for group {}", leAudioDevice->group_id_);
      alarm_cancel(instance->multi_read_quirk_timer_);
    }

    if (status == GATT_DATABASE_OUT_OF_SYNC) {
      instance->ClearDeviceInformationAndStartSearch(leAudioDevice);
      return;
    }
    if (status != GATT_SUCCESS) {
      log::error("Failed to read multiple attributes, conn_id: 0x{:04x}, status: 0x{:02x}", conn_id,
                 +status);
      return;
    }

    size_t position = 0;
    int index = 0;
    while (position < total_len) {
      if (index >= handles.num_attr || index >= GATT_MAX_READ_MULTI_HANDLES) {
        log::error("Received more values than requested attributes");
        break;
      }
      if (position + 2 > total_len) {
        log::warn("Multi read was too long, length truncated conn_id: 0x{:04x}", conn_id);
        break;
      }
      uint8_t* ptr = value + position;
      uint16_t len;
      STREAM_TO_UINT16(len, ptr);
      uint16_t hdl = handles.handles[index];

      if (position + 2 + len > total_len) {
        log::warn("Multi read was too long, value truncated conn_id: 0x{:04x} handle: 0x{:04x}",
                  conn_id, hdl);
        break;
      }

      OnGattReadRspStatic(conn_id, status, hdl, len, ptr,
                          (index == (handles.num_attr - 1)) ? data : nullptr);

      position += len + 2; /* skip the length of data */
      index++;
    }

    if (handles.num_attr != index) {
      log::warn("Attempted to read {} handles, but received just {} values", +handles.num_attr,
                index);
    }
  }

  void LeAudioHealthSendRecommendation(const RawAddress& address, int group_id,
                                       LeAudioHealthBasedAction action) {
    log::debug("{}, {}, {}", address, group_id, ToString(action));

    if (address != RawAddress::kEmpty && leAudioDevices_.FindByAddress(address)) {
      callbacks_->OnHealthBasedRecommendationAction(address, action);
    }

    if (group_id != bluetooth::groups::kGroupUnknown && aseGroups_.FindById(group_id)) {
      callbacks_->OnHealthBasedGroupRecommendationAction(group_id, action);
    }
  }

  void IsoCigEventsCb(uint16_t event_type, void* data) {
    switch (event_type) {
      case bluetooth::hci::iso_manager::kIsoEventCigOnCreateCmpl: {
        auto* evt = static_cast<cig_create_cmpl_evt*>(data);
        LeAudioDeviceGroup* group = aseGroups_.FindById(evt->cig_id);
        log::assert_that(group, "Group id: {} is null", evt->cig_id);
        groupStateMachine_->ProcessHciNotifOnCigCreate(group, evt->status, evt->cig_id,
                                                       evt->conn_handles);
      } break;
      case bluetooth::hci::iso_manager::kIsoEventCigOnRemoveCmpl: {
        auto* evt = static_cast<cig_remove_cmpl_evt*>(data);
        LeAudioDeviceGroup* group = aseGroups_.FindById(evt->cig_id);
        log::assert_that(group, "Group id: {} is null", evt->cig_id);
        groupStateMachine_->ProcessHciNotifOnCigRemove(evt->status, group);
        remove_group_if_possible(group);
      } break;
      case bluetooth::hci::iso_manager::kIsoEventCigOnAddConfigCmpl: {
        auto* evt = static_cast<add_cig_config_cmpl_evt*>(data);
        LeAudioDeviceGroup* group = aseGroups_.FindById(evt->cig_id);
        log::assert_that(group, "Group id: {} is null", evt->cig_id);
        groupStateMachine_->ProcessHciNotifOnCigAddConfig(group, evt->status, evt->cig_id,
                                                          evt->config_id);
      } break;
      default:
        log::error("Invalid event {}", event_type);
    }
  }

  void IsoCisEventsCb(uint16_t event_type, void* data) {
    switch (event_type) {
      case bluetooth::hci::iso_manager::kIsoEventCisDataAvailable: {
        auto* event = static_cast<bluetooth::hci::iso_manager::cis_data_evt*>(data);

        if (DsaDataConsume(event)) {
          return;
        }

        if (audio_receiver_state_ != AudioState::STARTED) {
          log::error("receiver state not ready, current state={}", ToString(audio_receiver_state_));
          break;
        }

        HandleIncomingCisData(event->p_msg->data + event->p_msg->offset,
                              event->p_msg->len - event->p_msg->offset, event->cis_conn_hdl,
                              event->ts);
      } break;
      case bluetooth::hci::iso_manager::kIsoEventCisEstablishCmpl: {
        auto* event = static_cast<bluetooth::hci::iso_manager::cis_establish_cmpl_evt*>(data);

        LeAudioDevice* leAudioDevice =
                leAudioDevices_.FindByCisConnHdl(event->cig_id, event->cis_conn_hdl);
        if (!leAudioDevice) {
          log::error("no bonded Le Audio Device with CIS: {}", event->cis_conn_hdl);
          break;
        }
        LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

        if (event->max_pdu_c_to_p > 0) {
          group->SetTransportLatency(bluetooth::le_audio::types::kLeAudioDirectionSink,
                                     event->trans_lat_c_to_p);
        }
        if (event->max_pdu_p_to_c > 0) {
          group->SetTransportLatency(bluetooth::le_audio::types::kLeAudioDirectionSource,
                                     event->trans_lat_p_to_c);
        }

        if (leAudioHealthStatus_ && (event->status != HCI_SUCCESS)) {
          leAudioHealthStatus_->AddStatisticForGroup(
                  group, LeAudioHealthGroupStatType::STREAM_CREATE_CIS_FAILED);
        }

        groupStateMachine_->ProcessHciNotifCisEstablished(group, leAudioDevice, event);
      } break;
      case bluetooth::hci::iso_manager::kIsoEventCisDisconnected: {
        auto* event = static_cast<bluetooth::hci::iso_manager::cis_disconnected_evt*>(data);

        LeAudioDevice* leAudioDevice =
                leAudioDevices_.FindByCisConnHdl(event->cig_id, event->cis_conn_hdl);
        if (!leAudioDevice) {
          log::error("no bonded Le Audio Device with CIS: {}", event->cis_conn_hdl);
          break;
        }
        LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

        groupStateMachine_->ProcessHciNotifCisDisconnected(group, leAudioDevice, event);
      } break;
      case bluetooth::hci::iso_manager::kIsoEventCisUpdateCmpl: {
        auto* event = static_cast<bluetooth::hci::iso_manager::cis_update_evt*>(data);

        LeAudioDevice* leAudioDevice =
                leAudioDevices_.FindByCisConnHdl(event->cig_id, event->cis_conn_hdl);
        if (!leAudioDevice) {
          log::error("no bonded Le Audio Device with CIS: {}", event->cis_conn_hdl);
          break;
        }
        LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);
        if (!group) {
          log::error("group is null for device: {}", leAudioDevice->address_);
          break;
        }
        groupStateMachine_->ProcessHciNotifCisUpdated(group, leAudioDevice, event);
      } break;
      default:
        log::info(", Not handled ISO event");
        break;
    }
  }

  void IsoSetupIsoDataPathCb(uint8_t status, uint16_t conn_handle, uint8_t cig_id) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByCisConnHdl(cig_id, conn_handle);
    /* In case device has been disconnected before data path was setup */
    if (!leAudioDevice) {
      log::warn("Device for CIG {} and using cis_handle 0x{:04x} is disconnected.", cig_id,
                conn_handle);
      return;
    }
    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

    instance->groupStateMachine_->ProcessHciNotifSetupIsoDataPath(group, leAudioDevice, status,
                                                                  conn_handle);
  }

  void IsoRemoveIsoDataPathCb(uint8_t status, uint16_t conn_handle, uint8_t cig_id) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByCisConnHdl(cig_id, conn_handle);

    /* If CIS has been disconnected just before ACL being disconnected by the
     * remote device, leAudioDevice might be already cleared i.e. has no
     * information about conn_handle, when the data path remove compete arrives.
     */
    if (!leAudioDevice) {
      log::warn("Device for CIG {} and using cis_handle 0x{:04x} is disconnected.", cig_id,
                conn_handle);
      return;
    }

    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

    instance->groupStateMachine_->ProcessHciNotifRemoveIsoDataPath(group, leAudioDevice, status,
                                                                   conn_handle);
  }

  void updateLexAvailableTransportDevices(uint64_t bdAddr) {
    if (bdAddr != 0xFFFFFFFFFFFFFFFF) {
      std::array<uint8_t, 6> addr = {static_cast<uint8_t>((bdAddr >> 40) & 0xFF),
                                     static_cast<uint8_t>((bdAddr >> 32) & 0xFF),
                                     static_cast<uint8_t>((bdAddr >> 24) & 0xFF),
                                     static_cast<uint8_t>((bdAddr >> 16) & 0xFF),
                                     static_cast<uint8_t>((bdAddr >> 8) & 0xFF),
                                     static_cast<uint8_t>((bdAddr) & 0xFF)};
      RawAddress rawAddress(addr);
      log::info("Updating Transport device {}", rawAddress.ToString());
      auto it = std::find(lexAvailableTransportDevices_.begin(),
          lexAvailableTransportDevices_.end(), rawAddress);
      if (it == lexAvailableTransportDevices_.end()) {
        lexAvailableTransportDevices_.push_back(rawAddress);
      }
    }
  }

  void QhciVscEvt(uint16_t delay, uint8_t mode, uint64_t bdAddr) {
    updateLexAvailableTransportDevices(bdAddr);
    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", active_group_id_);
      return;
    }
    log::warn("{} delay {} mode, streaming={}, pendingConfiguration={},\
        audio_sender_state_={}", delay, mode, group->IsStreaming(),
        group->IsPendingConfiguration(), audio_sender_state_);
    if (mode != 0xFF) {
      group->stream_conf.stream_params.sink.stream_config.mode = mode;
      if (group->IsStreaming() && !group->IsPendingConfiguration() &&
          audio_sender_state_ == AudioState::STARTED) {
        log::warn("updating mode to bt audio hal");
        group->UpdateCisConfiguration(bluetooth::le_audio::types::kLeAudioDirectionSink);
        CodecManager::GetInstance()->UpdateActiveAudioConfig(
          group->stream_conf.stream_params, group->stream_conf.codec_id,
          [weak_ptr = weak_factory_.GetWeakPtr()](
                  const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
            if (weak_ptr) {
              weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
            }
          });
        ConfirmLocalAudioSourceStreamingRequest(true);
      } else {
        log::debug("defer updating mode to bt audio hal");
      }
    }
    if (delay != 0xFFFF) {
      group->stream_conf.stream_params.sink.stream_config.peer_delay_ms = delay;
      if (group->IsStreaming() && !group->IsPendingConfiguration() &&
          audio_sender_state_ == AudioState::STARTED) {
        log::warn("updating delay to bt audio hal");
        group->UpdateCisConfiguration(bluetooth::le_audio::types::kLeAudioDirectionSink);
        CodecManager::GetInstance()->UpdateActiveAudioConfig(
          group->stream_conf.stream_params, group->stream_conf.codec_id,
          [weak_ptr = weak_factory_.GetWeakPtr()](
                  const bluetooth::le_audio::stream_config& config, uint8_t remote_direction) {
            if (weak_ptr) {
              weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
            }
          });
        ConfirmLocalAudioSourceStreamingRequest(true);
      } else {
        log::debug("defer updating delay to bt audio hal");
      }
    }
  }

  void AclLinkdownEvt(const RawAddress& bd_addr, tBT_TRANSPORT transport) {
    log::info("bd_addr={}, transport={}", bd_addr, transport);

    if (transport != BT_TRANSPORT_LE)
      return;

    auto it = std::find(lexAvailableTransportDevices_.begin(),
        lexAvailableTransportDevices_.end(), bd_addr);
    if (it != lexAvailableTransportDevices_.end()) {
      log::info("found device in lexAvailableTransportDevices to remove.");
      lexAvailableTransportDevices_.erase(
          std::remove(lexAvailableTransportDevices_.begin(),
          lexAvailableTransportDevices_.end(), (*it)),
          lexAvailableTransportDevices_.end());
    }
  }

  void IsoLinkQualityReadCb(uint16_t conn_handle, uint8_t cig_id, uint32_t tx_unacked_packets,
                            uint32_t tx_flushed_packets, uint32_t tx_last_subevent_packets,
                            uint32_t retransmitted_packets, uint32_t crc_error_packets,
                            uint32_t rx_unreceived_packets, uint32_t duplicate_packets) {
    LeAudioDevice* leAudioDevice = leAudioDevices_.FindByCisConnHdl(cig_id, conn_handle);
    if (!leAudioDevice) {
      log::warn("device under connection handle: 0x{:x}, has been disconnecected in meantime",
                conn_handle);
      return;
    }
    LeAudioDeviceGroup* group = aseGroups_.FindById(leAudioDevice->group_id_);

    instance->groupStateMachine_->ProcessHciNotifIsoLinkQualityRead(
            group, leAudioDevice, conn_handle, tx_unacked_packets, tx_flushed_packets,
            tx_last_subevent_packets, retransmitted_packets, crc_error_packets,
            rx_unreceived_packets, duplicate_packets);
  }

  void HandlePendingDeviceRemove(LeAudioDeviceGroup* group) {
    for (auto device = group->GetFirstDevice(); device != nullptr;
         device = group->GetNextDevice(device)) {
      if (device->GetConnectionState() == DeviceConnectState::REMOVING) {
        if (device->closing_stream_for_disconnection_) {
          device->closing_stream_for_disconnection_ = false;
          log::info("Disconnecting group id: {}, address: {}", group->group_id_, device->address_);
          bool force_acl_disconnect = device->autoconnect_flag_ && group->IsEnabled();
          DisconnectDevice(device, force_acl_disconnect);
        }
        group_remove_node(group, device->address_, true);
      }
    }
  }

  void HandlePendingDeviceDisconnection(LeAudioDeviceGroup* group) {
    log::debug("");

    auto leAudioDevice = group->GetFirstDevice();
    while (leAudioDevice) {
      if (leAudioDevice->closing_stream_for_disconnection_) {
        leAudioDevice->closing_stream_for_disconnection_ = false;
        log::debug("Disconnecting group id: {}, address: {}", group->group_id_,
                   leAudioDevice->address_);
        bool force_acl_disconnect = leAudioDevice->autoconnect_flag_ && group->IsEnabled();
        DisconnectDevice(leAudioDevice, force_acl_disconnect);
      }
      leAudioDevice = group->GetNextDevice(leAudioDevice);
    }
  }

  void UpdateAudioConfigToHal(const ::bluetooth::le_audio::stream_config& config,
                              uint8_t remote_direction) {
    log::debug("remote_direction: {}", remote_direction);

    if ((remote_direction & bluetooth::le_audio::types::kLeAudioDirectionSink) &&
        le_audio_source_hal_client_) {
      le_audio_source_hal_client_->UpdateAudioConfigToHal(config);
    }
    if ((remote_direction & bluetooth::le_audio::types::kLeAudioDirectionSource) &&
        le_audio_sink_hal_client_) {
      le_audio_sink_hal_client_->UpdateAudioConfigToHal(config);
    }
  }

  void NotifyUpperLayerGroupTurnedIdleDuringCall(int group_id) {
    if (!bluetooth::os::GetSystemPropertyBool(kNotifyUpperLayerAboutGroupBeingInIdleDuringCall,
                                              false)) {
      return;
    }

    /* If group is inactive, phone is in call and Group is not having CIS
     * connected, notify upper layer about it, so it can decide to create SCO if
     * it is in the handover case
     */
    if ((IsInCall() || IsInVoipCall()) && active_group_id_ == bluetooth::groups::kGroupUnknown) {
      callbacks_->OnGroupStatus(group_id, GroupStatus::TURNED_IDLE_DURING_CALL);
    }
  }

  void speed_start_setup(int group_id, LeAudioContextType context_type, int num_of_connected,
                         bool is_reconfig = false) {
    log::verbose("is_started {} is_reconfig {} num_of_connected {}, context: {}",
                 speed_tracker_.IsStarted(group_id), is_reconfig, num_of_connected,
                 ToString(context_type));
    if (!speed_tracker_.IsStarted(group_id)) {
      speed_tracker_.Init(group_id, context_type, num_of_connected);
    }
    if (is_reconfig) {
      speed_tracker_.ReconfigStarted();
    } else {
      speed_tracker_.StartStream();
    }
  }

  void speed_stop_reconfig(int group_id) {
    log::verbose("");
    if (!speed_tracker_.IsStarted(group_id)) {
      return;
    }

    speed_tracker_.ReconfigurationComplete();
  }

  void speed_stream_created(int group_id) {
    log::verbose("");
    if (!speed_tracker_.IsStarted(group_id)) {
      return;
    }

    speed_tracker_.StreamCreated();
  }

  void speed_stop_setup(int group_id) {
    log::verbose("");
    if (!speed_tracker_.IsStarted(group_id)) {
      return;
    }

    if (stream_speed_history_.size() == 10) {
      stream_speed_history_.pop_back();
    }

    speed_tracker_.StopStreamSetup();
    stream_speed_history_.emplace_front(speed_tracker_);
    speed_tracker_.Reset(group_id);
  }

  bool notifyGroupStreamStatusIfStatusChanged(int group_id, GroupStreamStatus groupStreamStatus) {
    GroupStreamStatus newGroupStreamStatus = GroupStreamStatus::IDLE;
    if (groupStreamStatus == GroupStreamStatus::STREAMING) {
      newGroupStreamStatus = GroupStreamStatus::STREAMING;
    }

    auto it = lastNotifiedGroupStreamStatusMap_.find(group_id);

    if (it != lastNotifiedGroupStreamStatusMap_.end()) {
      if (it->second != newGroupStreamStatus) {
        callbacks_->OnGroupStreamStatus(group_id, newGroupStreamStatus);
        it->second = newGroupStreamStatus;
        return true;
      }
      return false;
    }

    callbacks_->OnGroupStreamStatus(group_id, newGroupStreamStatus);
    lastNotifiedGroupStreamStatusMap_.emplace(group_id, newGroupStreamStatus);

    return true;
  }

  void handleAsymmetricPhyForUnicast(LeAudioDeviceGroup* group) {
    if (!group->asymmetric_phy_for_unidirectional_cis_supported) {
      return;
    }

    auto it = lastNotifiedGroupStreamStatusMap_.find(group->group_id_);

    if (it != lastNotifiedGroupStreamStatusMap_.end() &&
        it->second == GroupStreamStatus::STREAMING &&
        group->GetSduInterval(bluetooth::le_audio::types::kLeAudioDirectionSource) == 0) {
      SetAsymmetricBlePhy(group, true);
      return;
    }

    SetAsymmetricBlePhy(group, false);
  }

  void reconfigurationComplete(void) {
    // Check which directions were suspended
    uint8_t previously_active_directions = 0;
    if (audio_sender_state_ >= AudioState::READY_TO_START) {
      if (audio_receiver_state_ == AudioState::IDLE) {
        LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
        if (group &&
            (group->IsDirectionAvailableForConfiguration(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSource) ||
             group->HasCodecConfigurationForDirection(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSource))) {
          log::info("Reconfiguration complete for SNK since current context has SNK config");
          previously_active_directions |= bluetooth::le_audio::types::kLeAudioDirectionSource;
        }
      }
      previously_active_directions |= bluetooth::le_audio::types::kLeAudioDirectionSink;
    }
    if (audio_receiver_state_ >= AudioState::READY_TO_START) {
      if (audio_sender_state_ == AudioState::IDLE) {
        LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
        if (group &&
            (group->IsDirectionAvailableForConfiguration(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSink) ||
             group->HasCodecConfigurationForDirection(
                     configuration_context_type_,
                     bluetooth::le_audio::types::kLeAudioDirectionSink))) {
          log::info("Reconfiguration complete for SRC since current context has SRC config");
          previously_active_directions |= bluetooth::le_audio::types::kLeAudioDirectionSink;
        }
      }

      previously_active_directions |= bluetooth::le_audio::types::kLeAudioDirectionSource;
    }

    //make sure during reconfig completion clear the below flags,
    //which were set during some other use-case to Call.
    track_in_call_update_ = 0;
    defer_reconfig_complete_update_ = false;

    /* We are done with reconfiguration.
     * Clean state and if Audio HAL is waiting, cancel the request
     * so Audio HAL can Resume again.
     */
    CancelStreamingRequest();
    ReconfigurationComplete(previously_active_directions);
    speed_stop_reconfig(active_group_id_);
    SendAudioGroupCurrentCodecConfigChanged(aseGroups_.FindById(active_group_id_));
  }

  bool isConfigurationChanged(LeAudioDeviceGroup* group) {
    auto configured_context = group->GetConfigurationContextType();
    log::debug(" group_id: {} configured_context: {}, configuration_context_type_: {}",
               group->group_id_, bluetooth::common::ToString(configured_context),
               bluetooth::common::ToString(configuration_context_type_));
    return configured_context != configuration_context_type_;
  }

  uint8_t getEnabledDirections(int group_id) {
    /* Based on the Audio HAL resumed sessions,
     * this function returns which remote directions are expected to be in STREAMING state.
     */
    log::info("group_id: {}, audio_sender_state {}, audio_receiver_state {}", group_id,
              bluetooth::common::ToString(audio_sender_state_),
              bluetooth::common::ToString(audio_receiver_state_));
    uint8_t enabled_remote_directions = 0;

    auto group = aseGroups_.FindById(group_id);
    if (!isDynamicDirectionsEnabled(group)) {
      log::debug("Dynamic Directions mode is not enabled.");
      if (group && group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_QOS_CONFIGURED) {
        log::info("group_id: {} is suspending.", group_id);
        return 0;
      }
      return bluetooth::le_audio::types::kLeAudioDirectionBoth;
    }

    if (group_id != active_group_id_) {
      log::warn("group_id: {} does not match active_group_id: {}", group_id, active_group_id_);
      return enabled_remote_directions;
    }

    if (audio_sender_state_ == AudioState::READY_TO_START ||
        audio_sender_state_ == AudioState::STARTED ||
        (audio_sender_state_ == AudioState::ISO_PARAMETER_UPDATE_TRANSITION &&
         group->GetTargetState() == AseState::BTA_LE_AUDIO_ASE_STATE_STREAMING)) {
      enabled_remote_directions |= bluetooth::le_audio::types::kLeAudioDirectionSink;
    }

    if (audio_receiver_state_ == AudioState::READY_TO_START ||
        audio_receiver_state_ == AudioState::STARTED) {
      enabled_remote_directions |= bluetooth::le_audio::types::kLeAudioDirectionSource;
    }
    return enabled_remote_directions;
  }

  void handleAutonomouseStreamRelease(LeAudioDeviceGroup* group) {
    /* Remote device releases all the ASEs autonomusly. This should not happen and not sure what
     * is the remote device intention. If remote wants stop the stream then MCS shall be used to
     * stop the stream in a proper way. For a phone call, GTBS shall be used. For now we assume
     * this device has does not want to be used for streaming and mark it as Inactive.
     */

    group->PrintDebugState();
    if (group->GetAvailableContexts().none()) {
      log::info("group_id: {} autonomous release due to unavailable contexts.", group->group_id_);
      /* This update will also make device inactive, but when available context will be back,
       * it will bring device active again.
       */
      UpdateLocationsAndContextsAvailability(group, true);
    } else {
      groupSetAndNotifyInactive(/* autonomous_inactive */ true);
    }
  }

  void OnStateMachineInvalidStatusCb(int group_id, StateMachineInvalidStatus invalid_state) {
    auto group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("Group_id: {} not found, invalid_state received: {}", group_id, invalid_state);
      return;
    }

    auto current_sm_state = group->GetState();
    auto target_sm_state = group->GetTargetState();

    log::error("group_id: {}: state: {}, target_state: {}, invalid_state: {}", group_id,
               ToString(current_sm_state), ToString(target_sm_state), invalid_state);
    group->PrintDebugState();

    if (group->IsInTransition()) {
      log::info("Group is in transition just stop it and let state machine to handle it");
      groupStateMachine_->StopStream(group);
      return;
    }

    if (current_sm_state == AseState::BTA_LE_AUDIO_ASE_STATE_IDLE ||
        current_sm_state == AseState::BTA_LE_AUDIO_ASE_STATE_CODEC_CONFIGURED) {
      log::error(
              "Group_id {} in {} state and not in transition, invalid_state {} should not happen. "
              "Most likely a remote issue - ignore it",
              group_id, ToString(current_sm_state), invalid_state);
      return;
    }

    log::info(" Invalid state during the streaming, make sure Audio HAL is aware of it");
    if (invalid_state == StateMachineInvalidStatus::AUTONOMOUS_DISABLE) {
      handleAutonomouseStreamRelease(group);
    } else {
      groupSetAndNotifyInactive(group);
    }
    groupStateMachine_->StopStream(group);
  }

  void OnStateMachineStatusReportCb(int group_id, GroupStreamStatus status) {
    /* When switching stream between two group, it is important to keep track if given status is for
     * active group or not in order to proper Audio HAL notifications.
     * It means, we should update Audio HAL and clear common resources when group is an active group
     * or active group is already cleared.
     */
    bool is_active_group_operation =
            (group_id == active_group_id_ || active_group_id_ == bluetooth::groups::kGroupUnknown);

    log::info(
            "status: {},  group_id: {}, audio_sender_state {}, audio_receiver_state {}, "
            "is_active_group_operation {}",
            bluetooth::common::ToString(status), group_id,
            bluetooth::common::ToString(audio_sender_state_),
            bluetooth::common::ToString(audio_receiver_state_), is_active_group_operation);
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);

    bool stream_status_changed = notifyGroupStreamStatusIfStatusChanged(group_id, status);

    switch (status) {
      case GroupStreamStatus::STREAMING: {
        unlockConnParamsForStreaming(group);
        if (!is_active_group_operation) {
          log::error("Streaming group {} is no longer active. Stop the group.", group_id);
          GroupStop(group_id);
          return;
        }

        speed_stream_created(group_id);

        LogStreamStarted(group, active_group_id_, configuration_context_type_);

        if (leAudioHealthStatus_) {
          leAudioHealthStatus_->AddStatisticForGroup(
                  group, LeAudioHealthGroupStatType::STREAM_CREATE_SUCCESS);
        }

        if (!group) {
          log::error("Group {} does not exist anymore. This shall not happen", group_id);
          return;
        }

        // handleAsymmetricPhyForUnicast(group);

        if ((audio_sender_state_ == AudioState::IDLE) &&
            (audio_receiver_state_ == AudioState::IDLE)) {
          /* Audio Framework is not interested in the stream anymore.
           * Just stop streaming
           */
          log::warn("Stopping stream for group {} as AF not interested.", group_id);
          speed_stop_setup(group_id);
          groupStateMachine_->StopStream(group);
          return;
        }

        /* It might happen that the configuration has already changed, while
         * the group was in the ongoing reconfiguration. We should stop the
         * stream and reconfigure once again.
         */
        if (isConfigurationChanged(group)) {
          log::debug(
                  "The configuration {} is no longer valid. Stopping the stream to "
                  "reconfigure to {}",
                  ToString(group->GetConfigurationContextType()),
                  ToString(configuration_context_type_));
          speed_stop_setup(group_id);
          initReconfiguration(group, group->GetConfigurationContextType(),
                              configuration_context_type_);
          return;
        }

        if ((audio_sender_state_ != AudioState::READY_TO_START &&
             audio_sender_state_ != AudioState::STARTED) &&
            audio_receiver_state_ == AudioState::READY_TO_START &&
            !audio_hal_is_capable_to_send_empty_metadata_) {
          /*
           * Warning - sending additional Local Source configuration for the Audio HAL which is
           * not capable to send empty metadata, as it has another issue with being not able to
           * start Recording scenarios when there is no configuration update on the Encoding
           * session first.
           */
          log::info("Sending additional UpdateConfig signal on encoding session");
          CodecManager::GetInstance()->UpdateActiveAudioConfig(
                  group->stream_conf.stream_params,
                  group->stream_conf.codec_id,
                  [weak_ptr = weak_factory_.GetWeakPtr()](
                          const bluetooth::le_audio::stream_config& config,
                          uint8_t remote_direction) {
                    if (weak_ptr) {
                      weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
                    }
                  },
                  ::bluetooth::le_audio::types::kLeAudioDirectionSink);
        }

        if (!IsInCall() && defer_media_reconfig_) {
          in_call_ = true;
          defer_media_reconfig_ = false;
          SetInCall(false);
        }
        if (audio_sender_state_ == AudioState::READY_TO_START) {
          startSendingAudioWrapper(group);
          if (!com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization()) {
            auto metadata_contexts = get_bidirectional(local_metadata_context_types_);
            if (metadata_contexts.test(LeAudioContextType::VOICEASSISTANTS)) {
              log::info(" audio sender: NotifyVaSessionStarted");
              if (group) {
                bluetooth::vap::GetVapServer()->NotifyVaSessionStarted(
                        GetGroupDevices(group->group_id_), true);
              }
            }
          }
        } else if (audio_sender_state_ == AudioState::STARTED) {
          /* If we are already sending, the initial configuration was already sent and
           * we might need to just update the current channel mixing information.
           */
          CodecManager::GetInstance()->UpdateActiveAudioConfig(
                  group->stream_conf.stream_params, group->stream_conf.codec_id,
                  [weak_ptr = weak_factory_.GetWeakPtr()](
                          const bluetooth::le_audio::stream_config& config,
                          uint8_t remote_direction) {
                    if (weak_ptr) {
                      weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
                    }
                  },
                  ::bluetooth::le_audio::types::kLeAudioDirectionSink);
        }

        if (audio_receiver_state_ == AudioState::READY_TO_START) {
          startReceivingAudioWrapper(group);
          if (!com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization()) {
            auto metadata_contexts = get_bidirectional(local_metadata_context_types_);
            if (metadata_contexts.test(LeAudioContextType::VOICEASSISTANTS)) {
              log::info(" audio receiver: NotifyVaSessionStarted");
              if (group) {
                bluetooth::vap::GetVapServer()->NotifyVaSessionStarted(
                        GetGroupDevices(group->group_id_), true);
              }
            }
          }
        } else if (audio_receiver_state_ == AudioState::STARTED) {
          /* If we are already receiving, the initial configuration was already sent and
           * we might need to just update the current channel mixing information.
           */
          CodecManager::GetInstance()->UpdateActiveAudioConfig(
                  group->stream_conf.stream_params, group->stream_conf.codec_id,
                  [weak_ptr = weak_factory_.GetWeakPtr()](
                          const bluetooth::le_audio::stream_config& config,
                          uint8_t remote_direction) {
                    if (weak_ptr) {
                      weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
                    }
                  },
                  bluetooth::le_audio::types::kLeAudioDirectionSource);
        } else if (!audio_hal_is_capable_to_send_empty_metadata_) {
          log::info("Audio HAL which is not able to set empty metadata");
          if (group->GetConfigurationContextType() != LeAudioContextType::CONVERSATIONAL &&
              group->cig.GetConnectedCisDirections().source) {
            /* If in some way, Bluetooth started bidirectional stream without Resume on the DECODING
             * Session, and this is not a CONVERSATIONAL context type, let makes sure that fall
             * back to unidirectional scenario.
             * CONVERSATIONAL context type is used also during Ringtone, and in this case DECODING
             * session might be not used, which is perfectly fine and fallback to unidirectional
             * is not expected.
             */
            StartVbcCloseTimeout();
          }
        }

        speed_stop_setup(group_id);
        if (com_android_bluetooth_flags_leaudio_improve_configuration_caching() &&
            stream_status_changed) {
          /* For the fresh started stream, let's check if there is no devices which should be
           * attached to the Stream
           */
          auto leAudioDeviceToActivate = group->GetFirstConnectedInactiveDevice();
          if (leAudioDeviceToActivate) {
            AttachToStreamingGroupIfNeeded(leAudioDeviceToActivate);
          }
        }
        break;
      }
      case GroupStreamStatus::SUSPENDED:
        speed_tracker_.Reset(group_id);

        if (is_active_group_operation) {
          /** Stop Audio but don't release all the Audio resources */
          SuspendAudio();
          notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
          notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
        }
        break;
      case GroupStreamStatus::CONFIGURED_BY_USER:
        if (is_active_group_operation) {
          log::warn("track_in_call_update_: {}, defer_reconfig_complete_update_:{}",
                    track_in_call_update_, defer_reconfig_complete_update_);
          if (IsInCall()) {
            if(track_in_call_update_ != 0) {
              if (track_in_call_update_ == IN_CALL_UPDATE_FROM_BT_APP_AND_BT_HAL) {
                log::warn("Both BT App and UpdateMetadata received for call,"
                          " send reconfigurationComplete to BT HAL");
                reconfigurationComplete();
                notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
                notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
              } else {
                defer_reconfig_complete_update_ = true;
                log::warn("Both BT App and UpdateMetadata not received for call,"
                          " Don't send reconfigurationComplete to BT HAL now");
              }
            } else {
              log::warn("Wait for ases streaming notification from remote,"
                        " as it is stand-alone call usecase");
              if (group && group->IsStreamingPendingTargetState()) {
                group->ClearStreamingPendingTargetState();
                auto remote_direction =
                        kLeAudioContextAllRemoteSource.test(configuration_context_type_)
                                ? bluetooth::le_audio::types::kLeAudioDirectionSource
                                : bluetooth::le_audio::types::kLeAudioDirectionSink;
                auto config_ =
                        audioContextTypeManager_->GetAudioContextsForTheGroup(group,
                          get_remote_directions_for_context_type_manager(remote_direction));
                auto remote_contexts = config_.second;

                GroupStream(group, configuration_context_type_, remote_contexts);
              }
              if (defer_call_reconfig_) {
                in_call_ = false;
                defer_call_reconfig_ = false;
                SetInCall(true);
              }
              /* Dual mode, HFP preferred audio profile for call: metadata
               * update triggered reconfiguration completes with audio states
               * in RELEASING. Reset to IDLE to allow HFP SCO via IsInIdle().
               */
              if (group && IsPreferredProfileLeAudioInDualMode(group) &&
                  (audio_receiver_state_ == AudioState::RELEASING ||
                   audio_sender_state_ == AudioState::RELEASING)) {
                log::warn(
                    "Reconfig completed for metadata-triggered reconfig in"
                    " dual mode call use case, updating reconfigurationComplete");
                reconfigurationComplete();
                notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
                notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
              }
            }
          } else {
            reconfigurationComplete();
            notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
            notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
          }
        }
        break;
      case GroupStreamStatus::CONFIGURED_AUTONOMOUS:
        /* This state is notified only when
         * groups stays into CONFIGURED state after
         * STREAMING. Peer device uses cache. For the moment
         * it is handled same as IDLE
         */
      case GroupStreamStatus::IDLE: {
        if (is_active_group_operation) {
          if (group && IsoUpdatePolicy::IsTeardownCisRequired(*group)) {
            if (sw_enc_left) {
              sw_enc_left.reset();
            }
            if (sw_enc_right) {
              sw_enc_right.reset();
            }
            if (sw_dec_left) {
              sw_dec_left.reset();
            }
            if (sw_dec_right) {
              sw_dec_right.reset();
            }
          }
          CleanCachedMicrophoneData();
        }

        log::debug("configuration_context_type_= {}.", ToString(configuration_context_type_));
        if (group) {
          // handleAsymmetricPhyForUnicast(group);
          UpdateLocationsAndContextsAvailability(group);
          if (!group->IsPendingConfiguration() && !group->IsAbrPending()) {
              log::info("sink_monitor_mode_: {}, defer_notify_inactive_until_stop_: {}, "
                        "defer_notify_active_until_stop_: {}, "
                        "defer_source_suspend_ack_until_stop_: {}, "
                        "defer_sink_suspend_ack_until_stop_: {}", sink_monitor_mode_,
                        defer_notify_inactive_until_stop_, defer_notify_active_until_stop_,
                        defer_source_suspend_ack_until_stop_, defer_sink_suspend_ack_until_stop_);

              if (sink_monitor_mode_) {
                notifyAudioLocalSink(UnicastMonitorModeStatus::SUSPENDED);
              }

              log::info("source_monitor_mode_: {}", source_monitor_mode_);
              if (source_monitor_mode_) {
                notifyAudioLocalSource(UnicastMonitorModeStatus::SUSPENDED);
              }

            if (defer_source_suspend_ack_until_stop_) {
              defer_source_suspend_ack_until_stop_ = false;
              ackHalSuspendRequest(true);
            }

            if (defer_sink_suspend_ack_until_stop_) {
              defer_sink_suspend_ack_until_stop_ = false;
              ackHalSuspendRequest(false);
            }

            if (configuration_context_type_ == LeAudioContextType::GAME ||
                configuration_context_type_ == LeAudioContextType::LIVE) {
              log::info("clear source local_metadata_context_types_");
              local_metadata_context_types_.source.clear();
              audioContextTypeManager_->OverrideContextTypes(
                                          {AudioContexts(), AudioContexts()});
            }

            log::info("active_group_id_: {}", active_group_id_);
            if (defer_notify_active_until_stop_ && defer_notify_inactive_until_stop_) {
              CheckAndNotifyGroupInactive(group_id);
              CheckAndNotifyGroupActive(active_group_id_);
              defer_notify_active_until_stop_ = false;
              defer_notify_inactive_until_stop_ = false;
            } else if (defer_notify_inactive_until_stop_) {
              CheckAndNotifyGroupInactive(group_id);
              defer_notify_inactive_until_stop_ = false;
            }

            if (group->IsSuspendedForReconfiguration()) {
              reconfigurationComplete();
            } else {
              if (!((status == GroupStreamStatus::IDLE) &&
                    (active_group_id_ != group->group_id_) &&
                    (audio_sender_state_ == AudioState::STARTED))) {
                CancelStreamingRequest();
              }
            }
          }

          if (group->IsPendingConfiguration() || group->IsAbrPending()) {
            if (!is_active_group_operation) {
              log::info("Clear pending configuration flag for group {}", group->group_id_);
              group->ClearPendingConfiguration();
              group->ClearAbrPending();
            } else {
              log::debug(
                      "Pending configuration for group_id: {} pre_configuration_context_type_ : {} "
                      "-> configuration_context_type_ {}",
                      group->group_id_, ToString(pre_configuration_context_type_),
                      ToString(configuration_context_type_));
              auto remote_direction =
                      kLeAudioContextAllRemoteSource.test(configuration_context_type_)
                              ? bluetooth::le_audio::types::kLeAudioDirectionSource
                              : bluetooth::le_audio::types::kLeAudioDirectionSink;

              auto config = audioContextTypeManager_->GetAudioContextsForTheGroup(
                      group, get_remote_directions_for_context_type_manager(remote_direction));
              auto remote_contexts = config.second;
              log::verbose(
                      "Pending configuration 2 pre_configuration_context_type_ : {} -> "
                      "configuration_context_type_ {}",
                      ToString(pre_configuration_context_type_),
                      ToString(configuration_context_type_));
              if ((group->IsAbrPending() ||
                   (configuration_context_type_ != pre_configuration_context_type_)) &&
                  (remote_contexts.sink.any() || remote_contexts.source.any()) &&
                  GroupStream(group, configuration_context_type_, remote_contexts)) {
                /* If configuration succeed wait for new status. */
                return;
              }
              log::info("Clear pending configuration flag for group {}", group->group_id_);
              group->ClearPendingConfiguration();
              reconfigurationComplete();
            }
          }
        }

        speed_tracker_.Reset(group_id);

        if (group) {
          NotifyUpperLayerGroupTurnedIdleDuringCall(group->group_id_);
          HandlePendingDeviceRemove(group);
          HandlePendingDeviceDisconnection(group);
          if (!com_android_bluetooth_flags_leaudio_vap_direct_jni_synchronization()) {
            log::info(" Status Idle: NotifyVaSessionStopped");
            bluetooth::vap::GetVapServer()->NotifyVaSessionStopped(
                    GetGroupDevices(group->group_id_), true);
          }
        }

        break;
      }
      case GroupStreamStatus::RELEASING_AUTONOMOUS:
        log::warn("Group {} is doing autonomous release, make it inactive", group_id);
        if (group) {
          handleAutonomouseStreamRelease(group);
          SetAudioSenderState(AudioState::IDLE);
          SetAudioReceiverState(AudioState::IDLE);
        }
        break;
      case GroupStreamStatus::RELEASING:
      case GroupStreamStatus::SUSPENDING:
        if (!group) {
          log::error("Group {} does not exist anymore. This shall not happen", group_id);
          SetAudioSenderState(AudioState::IDLE);
          SetAudioReceiverState(AudioState::IDLE);
          return;
        }
        log::debug("defer_notify_inactive_until_stop_: {}", defer_notify_inactive_until_stop_);
        if (!defer_notify_inactive_until_stop_ &&
            active_group_id_ != bluetooth::groups::kGroupUnknown &&
            (active_group_id_ == group->group_id_) && !group->IsPendingConfiguration() &&
            (audio_sender_state_ == AudioState::STARTED ||
             audio_receiver_state_ == AudioState::STARTED) &&
            group->GetTargetState() != AseState::BTA_LE_AUDIO_ASE_STATE_IDLE &&
            !group->IsAbrPending()) {
          /* If releasing state is happening but it was not initiated either by
           * reconfiguration or Audio Framework actions either by the Active group change,
           * it means that it is some internal state machine error. This is very unlikely and
           * for now just Inactivate the group.
           */
          log::error("Internal state machine error for group {}", group_id);
          group->PrintDebugState();
          if (!group->IsReleasingOrIdle()) {
            defer_notify_inactive_until_stop_ = true;
          }
          groupSetAndNotifyInactive(/* autonomous_inactive */ false);
          SetAudioSenderState(AudioState::IDLE);
          SetAudioReceiverState(AudioState::IDLE);
          return;
        }

        /* Releasing state shall be always set here, because we do support only single group
         * streaming at the time.  */
        if (!IsoUpdatePolicy::IsTeardownCisRequired(*group)) {
          if (audio_sender_state_ != AudioState::IDLE) {
            SetAudioSenderState(AudioState::ISO_PARAMETER_UPDATE_TRANSITION);
          }
        } else if (audio_sender_state_ != AudioState::IDLE) {
          SetAudioSenderState(AudioState::RELEASING);
        }

        // TODO(b/524395220): If IPU is supported, the receiver path should also transition to
        // ISO_PARAMETER_UPDATE_TRANSITION instead of RELEASING.
        if (audio_receiver_state_ != AudioState::IDLE) {
          SetAudioReceiverState(AudioState::RELEASING);
        }

        if (group->IsPendingConfiguration() ||
            (is_active_group_operation && group->IsAbrPending())) {
          if (IsoUpdatePolicy::IsSuspensionRequired(*group) ||
              status == GroupStreamStatus::RELEASING) {
            log::info("Releasing for reconfiguration, don't send anything on CISes");
            SuspendedForReconfiguration();
            group->SetSuspendedForReconfiguration();
          } else {
            log::info("No suspension required, notify the reconfiguration for the iso update");
            NotifyNonSuspendedReconfigInitiated();
          }
        }
        break;
      default:
        break;
    }
  }

  void OnUpdatedCisConfiguration(int group_id, uint8_t direction) {
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!group) {
      log::error("Invalid group_id: {}", group_id);
      return;
    }
    group->UpdateCisConfiguration(direction);
  }

  void UpdateMetadataCb(AseState state, int cig_id, int cis_id,
       const std::vector<uint8_t>& data) {
    if (le_audio_source_hal_client_) {
      log::info("calling source Metadata Changed");
      le_audio_source_hal_client_->UpdateMetadataChanged(state,
          cig_id, cis_id, data);
    }
    if (le_audio_sink_hal_client_) {
      log::info("calling sink Metadata Changed");
      le_audio_sink_hal_client_->UpdateMetadataChanged(state,
          cig_id, cis_id, data);
    }
  }

  void OnActiveConfigUpdatedWithUpdatePacketSeqNum(
          int group_id, uint16_t update_packet_sequence_number,
          std::optional<bluetooth::le_audio::types::BidirectionalPair<uint16_t>> updated_sdu) {
    bool is_active_group_operation =
            (group_id == active_group_id_ || active_group_id_ == bluetooth::groups::kGroupUnknown);

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!is_active_group_operation) {
      log::error("Streaming group {} is no longer active. Stop the group.", group_id);
      GroupStop(group_id);
      return;
    }

    if (!group) {
      log::error("Group {} does not exist anymore. This shall not happen", group_id);
      return;
    }

    log::info("group_id: {}, update_packet_sequence_number: {}", group_id,
              update_packet_sequence_number);

    group->SetTargetUpdatePacketSequenceNumber(update_packet_sequence_number);

    auto update_receiver = [weak_ptr = weak_factory_.GetWeakPtr()](
                                   const bluetooth::le_audio::stream_config& config,
                                   uint8_t remote_direction) {
      if (weak_ptr) {
        weak_ptr->UpdateAudioConfigToHal(config, remote_direction);
      }
    };

    // NOTE: We currently only propagate ABR/IPU updates to the HAL for the Sink (downlink)
    // direction, as dynamic parameter updates are primarily supported/required for the
    // playback path in the ADSP offload implementation.
    CodecManager::GetInstance()->UpdateActiveAudioConfig(
            group->stream_conf.stream_params, group->stream_conf.codec_id, update_receiver,
            ::bluetooth::le_audio::types::kLeAudioDirectionSink, true,
            update_packet_sequence_number, updated_sdu);
  }

  void OnAbrTransitionInitiated(int group_id) {
    log::debug("group_id: {}", group_id);
    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (group) {
      InitAbrTransition(group);
    }
  }

  void InitAbrTransition(LeAudioDeviceGroup* group) {
    log::debug("group_id: {}", group->group_id_);
    group->SetAbrPending();
    groupStateMachine_->SuspendStream(group);
  }

  void OnIsoConfigurationUpdateCompleted(int group_id) {
    bool is_active_group_operation =
            (group_id == active_group_id_ || active_group_id_ == bluetooth::groups::kGroupUnknown);

    LeAudioDeviceGroup* group = aseGroups_.FindById(group_id);
    if (!is_active_group_operation) {
      log::error("Streaming group {} is no longer active. Stop the group.", group_id);
      GroupStop(group_id);
      return;
    }

    if (!group) {
      log::error("Group {} does not exist anymore. This shall not happen", group_id);
      return;
    }

    if ((audio_sender_state_ == AudioState::IDLE) && (audio_receiver_state_ == AudioState::IDLE)) {
      /* Audio Framework is not interested in the stream anymore.
       * Just stop streaming
       */
      log::warn("Stopping stream for group {} as AF not interested.", group_id);
      speed_stop_setup(group_id);
      groupStateMachine_->StopStream(group);
      return;
    }

    log::info(
            "group_id: {}, audio_sender_state {}, audio_receiver_state {}, "
            "is_active_group_operation {}",
            group_id, bluetooth::common::ToString(audio_sender_state_),
            bluetooth::common::ToString(audio_receiver_state_), is_active_group_operation);

    /* It might happen that the configuration has already changed, while
     * the group was in the ongoing reconfiguration. We should stop the
     * stream and reconfigure once again.
     */
    if (isConfigurationChanged(group)) {
      log::debug(
              "The configuration {} is no longer valid. Stopping the stream to "
              "reconfigure to {}",
              ToString(group->GetConfigurationContextType()),
              ToString(configuration_context_type_));
      speed_stop_setup(group_id);
      initReconfiguration(group, group->GetConfigurationContextType());
      return;
    }

    NotifyNonSuspendedReconfigComplete();
  }

  void SetAudioSenderState(AudioState state) {
    if (audio_sender_state_ == state) {
      return;
    }
    log::info("audio_sender_state_ changed from {} to {}", audio_sender_state_, state);
    audio_sender_state_ = state;
  }

  void SetAudioReceiverState(AudioState state) {
    if (audio_receiver_state_ == state) {
      return;
    }
    log::info("audio_receiver_state_ changed from {} to {}", audio_receiver_state_, state);
    audio_receiver_state_ = state;
  }

private:
  AppId app_id_;
  bluetooth::le_audio::LeAudioClientCallbacks* callbacks_;
  LeAudioDevices leAudioDevices_;
  LeAudioDeviceGroups aseGroups_;
  LeAudioGroupStateMachine* groupStateMachine_;
  std::shared_ptr<bluetooth::le_audio::AudioContextTypeManager> audioContextTypeManager_;
  int active_group_id_;
  LeAudioContextType pre_configuration_context_type_;
  LeAudioContextType configuration_context_type_;
  BidirectionalPair<AudioContexts> in_call_metadata_context_types_;
  BidirectionalPair<AudioContexts> local_metadata_context_types_;
  bool is_src_metadata_updated_before_resume_;
  StreamSpeedTracker speed_tracker_;
  std::deque<StreamSpeedTracker> stream_speed_history_;
  AudioDeviceActiveSpeedTracker audio_dev_active_tracker_;
  std::deque<AudioDeviceActiveSpeedTracker> audio_dev_active_tracker_history_;

  /* Microphone (s) */
  AudioState audio_receiver_state_;
  /* Speaker(s) */
  AudioState audio_sender_state_;
  /* Keep in call state. */
  bool in_call_;
  bool in_voip_call_;
  /* Listen for streaming status on Sink stream */
  bool sink_monitor_mode_;
  /* Sink stream status which has been notified to Service */
  std::optional<UnicastMonitorModeStatus> sink_monitor_notified_status_;
  /* Listen for streaming status on Source stream */
  bool source_monitor_mode_;
  /* Source stream status which has been notified to Service */
  std::optional<UnicastMonitorModeStatus> source_monitor_notified_status_;

  /*To track set inactive progress */
  bool defer_notify_inactive_until_stop_;
  /*To track set active progress */
  bool defer_notify_active_until_stop_;
  /*To track MM issued suspend progress */
  bool defer_sink_suspend_ack_until_stop_;
  bool defer_source_suspend_ack_until_stop_;
  /*To know whether MM sent sink track update Metadata */
  bool is_local_sink_metadata_available_;
  /*To track in call updates from BT app and BT HAL*/
  uint8_t track_in_call_update_;
  /*To track reconfig competle update sent to BT HAL*/
  bool defer_reconfig_complete_update_;

  /*To track call reconfig when call comes during other reconfiguration*/
  bool defer_call_reconfig_;
  /*To track media reconfig when call is pending for streaming */
  bool defer_media_reconfig_;

  static constexpr uint64_t kGroupConnectedWatchDelayMs = 3000;
  static constexpr uint64_t kRecoveryReconnectDelayMs = 2000;
  static constexpr uint64_t kAutoConnectAfterOwnDisconnectDelayMs = 1000;
  static constexpr uint64_t kCsisGroupMemberDelayMs = 5000;

  /* LeAudioHealthStatus */
  LeAudioHealthStatus* leAudioHealthStatus_ = nullptr;

  static constexpr char kNotifyUpperLayerAboutGroupBeingInIdleDuringCall[] =
          "persist.bluetooth.leaudio.notify.idle.during.call";

  static constexpr uint16_t kBapMinimumAttMtu = 64;

  /* Current stream configuration - used to set up the software codecs */
  LeAudioCodecConfiguration current_encoder_config_;
  LeAudioCodecConfiguration current_decoder_config_;

  /* Static Audio Framework session configuration.
   *  Resampling will be done inside the bt stack
   */
  LeAudioCodecConfiguration audio_framework_source_config = {
          .num_channels = 2,
          .sample_rate = bluetooth::audio::le_audio::kSampleRate48000,
          .bits_per_sample = bluetooth::audio::le_audio::kBitsPerSample16,
          .data_interval_us = LeAudioCodecConfiguration::kInterval10000Us,
  };

  LeAudioCodecConfiguration audio_framework_sink_config = {
          .num_channels = 2,
          .sample_rate = bluetooth::audio::le_audio::kSampleRate16000,
          .bits_per_sample = bluetooth::audio::le_audio::kBitsPerSample16,
          .data_interval_us = LeAudioCodecConfiguration::kInterval10000Us,
  };

  std::unique_ptr<bluetooth::le_audio::CodecInterface> sw_enc_left;
  std::unique_ptr<bluetooth::le_audio::CodecInterface> sw_enc_right;

  std::unique_ptr<bluetooth::le_audio::CodecInterface> sw_dec_left;
  std::unique_ptr<bluetooth::le_audio::CodecInterface> sw_dec_right;

  std::vector<uint8_t> encoded_data;
  std::unique_ptr<LeAudioSourceAudioHalClient> le_audio_source_hal_client_;
  std::unique_ptr<LeAudioSinkAudioHalClient> le_audio_sink_hal_client_;
  static constexpr uint64_t kAudioSuspentKeepIsoAliveTimeoutMs = 500;
  static constexpr uint64_t kAudioSuspentKeepIsoAliveDuringCallTimeoutMs = 500;
  static constexpr uint64_t kAudioDisableTimeoutMs = 3000;
  static constexpr uint64_t kAudioUpdateRelaxedConnIntervalTimeoutMs = 15000;
  static constexpr char kAudioSuspentKeepIsoAliveTimeoutMsProp[] =
          "persist.bluetooth.leaudio.audio.suspend.timeoutms";
  static constexpr uint64_t kAudioReconfigurationTimeoutMs = 1500;
  static constexpr uint64_t kAudioMultiReadQuirkTimeoutMs = 5000;
  alarm_t* close_vbc_timeout_;
  alarm_t* suspend_timeout_;

  /* Reconfiguration guard to make sure reconfiguration is not broken by unexpected Metadata change.
   * When Reconfiguration is scheduled then
   * 1. BT stack remembers local directions which should be resumed after reconfiguration
   * 2. Blocks another reconfiguration until:
   *      a) all the reconfigured directions has been resumed
   *      b) reconfiguration timeout fires
   */
  alarm_t* reconfiguration_timeout_;
  int reconfiguration_group_ = bluetooth::groups::kGroupUnknown;
  uint8_t reconfiguration_local_directions_ = 0;

  alarm_t* disable_timer_;
  alarm_t* multi_read_quirk_timer_;
  static constexpr uint64_t kDeviceAttachDelayMs = 500;

  uint32_t cached_channel_timestamp_ = 0;
  bluetooth::le_audio::CodecInterface* cached_channel_ = nullptr;

  std::map<int, GroupStreamStatus> lastNotifiedGroupStreamStatusMap_;

  std::vector<RawAddress> lexAvailableTransportDevices_;

  /* This is used for the workaround with Pixel HIDL Audio HAL */
  bool audio_hal_check_completed_ = false;

  /* Assume that  Audio HAL can send empty metadata when tracks are closed */
  bool audio_hal_is_capable_to_send_empty_metadata_ = true;

  /* Set once we have notified the upper layer that broadcast became inactive due
   * to GAME source metadata, so the notification is sent only on the edge and
   * not on every metadata update while broadcast is streaming. */
  bool game_broadcast_inactive_notified_ = false;

  // Member variables should appear before the WeakPtrFactory, to ensure
  // that any WeakPtrs are invalidated before its members
  // variable's destructors are executed, rendering them invalid.
  base::WeakPtrFactory<LeAudioClientImpl> weak_factory_{this};

  void ClientAudioInterfaceRelease() {
    auto group = aseGroups_.FindById(active_group_id_);
    if (!group) {
      log::error("Invalid group: {}", static_cast<int>(active_group_id_));
    } else {
      // handleAsymmetricPhyForUnicast(group);
      log::info("ClientAudioInterfaceRelease - cleanup");
    }

    auto result = CodecManager::GetInstance()->UpdateActiveUnicastAudioHalClient(
            le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), false);
    log::assert_that(result, "Could not update session to codec manager");

    result = groupStateMachine_->UpdateActiveUnicastAudioHalClient(
            le_audio_source_hal_client_.get(), le_audio_sink_hal_client_.get(), false);
    log::assert_that(result, "Could not update session to state machine");

    if (le_audio_source_hal_client_) {
      le_audio_source_hal_client_->Stop();
      le_audio_source_hal_client_.reset();
    }

    if (le_audio_sink_hal_client_) {
      /* Keep session set up to monitor streaming request. This is required if
       * there is another LE Audio device streaming (e.g. Broadcast) and via
       * the session callbacks special action from this Module would be
       * required e.g. to Unicast handover.
       */
      local_metadata_context_types_.sink.clear();
      le_audio_sink_hal_client_->Stop();
      le_audio_sink_hal_client_.reset();
    }

    local_metadata_context_types_.source.clear();
    setConfigurationContextType(LeAudioContextType::UNINITIALIZED);

    bluetooth::le_audio::MetricsCollector::Get()->OnStreamEnded(active_group_id_);
  }

  bool DsaDataConsume(bluetooth::hci::iso_manager::cis_data_evt* event) {
    if (active_group_id_ == bluetooth::groups::kGroupUnknown) {
      return false;
    }
    LeAudioDeviceGroup* group = aseGroups_.FindById(active_group_id_);
    if (!group || !group->dsa_.active) {
      return false;
    }

    if (group->dsa_.mode != DsaMode::ISO_SW) {
      log::warn("ISO packets received over HCI in DSA mode: {}", group->dsa_.mode);
      return false;
    }

    if (iso_data_callback == nullptr) {
      log::warn("Dsa data consumer not registered");
      return false;
    }

    uint16_t cis_conn_hdl = event->cis_conn_hdl;
    uint8_t* data = event->p_msg->data + event->p_msg->offset;
    uint16_t size = event->p_msg->len - event->p_msg->offset;
    uint32_t timestamp = event->ts;

    // Find LE Audio device
    LeAudioDevice* leAudioDevice = group->GetFirstDevice();
    while (leAudioDevice != nullptr) {
      if (leAudioDevice->GetDsaCisHandle() == cis_conn_hdl &&
          leAudioDevice->GetDsaDataPathState() == DataPathState::CONFIGURED) {
        break;
      }
      leAudioDevice = group->GetNextDevice(leAudioDevice);
    }
    if (leAudioDevice == nullptr) {
      log::warn("No LE Audio device found for CIS handle: {}", cis_conn_hdl);
      return false;
    }

    bool consumed = iso_data_callback(leAudioDevice->address_, cis_conn_hdl, data, size, timestamp);
    if (consumed) {
      return true;
    } else {
      log::verbose("ISO data consumer not ready to accept data");
      return false;
    }
  }

  void SetAsymmetricBlePhy(LeAudioDeviceGroup* group, bool asymmetric) {
    LeAudioDevice* leAudioDevice = group->GetFirstDevice();
    if (leAudioDevice == nullptr) {
      log::error("Shouldn't be called without a device.");
      return;
    }

    for (auto tmpDevice = leAudioDevice; tmpDevice != nullptr;
         tmpDevice = group->GetNextDevice(tmpDevice)) {
      log::info("tmpDevice->acl_asymmetric_: {}, asymmetric: {}, address: {}, acl_connected: {}",
                tmpDevice->acl_asymmetric_ == asymmetric, asymmetric, tmpDevice->address_,
                get_btm_client_interface().peer.BTM_IsAclConnectionUp(tmpDevice->address_,
                                                                      BT_TRANSPORT_LE));
      if (tmpDevice->acl_asymmetric_ == asymmetric ||
          !get_btm_client_interface().peer.BTM_IsAclConnectionUp(tmpDevice->address_,
                                                                 BT_TRANSPORT_LE)) {
        continue;
      }

      log::info("SetAsymmetricBlePhy: {} for {}", asymmetric, tmpDevice->address_);
      if (bluetooth::shim::GetController()->IsLeHdtSupported() &&
          get_btm_client_interface().peer.BTM_IsPhyHDTSupported(tmpDevice->address_,
                                                                BT_TRANSPORT_LE)) {
        log::info("{} set preferred PHY to HDT", tmpDevice->address_);
        stack::leConnectionSetPhy(tmpDevice->address_, PHY_LE_HDT,
                                                     asymmetric ? PHY_LE_1M : PHY_LE_HDT, 0);
      } else {
        stack::leConnectionSetPhy(tmpDevice->address_, PHY_LE_2M,
                                                     asymmetric ? PHY_LE_1M : PHY_LE_2M, 0);
      }
      tmpDevice->acl_asymmetric_ = asymmetric;
    }
  }
};

static void le_audio_health_status_callback(const RawAddress& addr, int group_id,
                                            LeAudioHealthBasedAction action) {
  if (instance) {
    instance->LeAudioHealthSendRecommendation(addr, group_id, action);
  }
}

const tBTA_GATTC_CBACK le_audio_gattc_callbacks = {
        .p_open_cb =
                [](tCONN_ID conn_id, tGATT_STATUS status, AppId app_id,
                   const RawAddress& remote_bda, tBT_TRANSPORT transport) {
                  if (instance) {
                    instance->OnGattConnected(status, conn_id, app_id, remote_bda, transport);
                  }
                },
        .p_close_cb =
                [](tCONN_ID conn_id, tGATT_STATUS /*status*/, AppId app_id,
                   const RawAddress& remote_bda, tBT_TRANSPORT /*transport*/,
                   tGATT_DISCONN_REASON reason) {
                  if (instance) {
                    instance->OnGattDisconnected(conn_id, app_id, remote_bda, reason);
                  }
                },
        .p_search_cmpl_cb =
                [](tCONN_ID conn_id, tGATT_STATUS status) {
                  if (instance) {
                    instance->OnServiceSearchComplete(conn_id, status);
                  }
                },
        .p_srvc_disc_done_cb =
                [](const RawAddress& remote_bda) {
                  if (instance) {
                    instance->OnGattServiceDiscoveryDone(remote_bda);
                  }
                },
        .p_notif_cb =
                [](tCONN_ID conn_id, const RawAddress& /*remote_bda*/, uint16_t handle,
                   uint16_t len, const uint8_t* value, bool is_notify, uint16_t cid,
                   bool /*maybe_truncated*/) {
                  if (instance) {
                    instance->LeAudioCharValueHandle(conn_id, handle, len, value, true);
                    if (!is_notify) {
                      BTA_GATTC_SendIndConfirm(conn_id, cid);
                    }
                  }
                },
        .p_srvc_chg_cb =
                [](const RawAddress& remote_bda, tCONN_ID /*conn_id*/) {
                  if (instance) {
                    instance->OnServiceChangeEvent(remote_bda);
                  }
                },
        .p_enc_cmpl_cb =
                [](AppId /*app_id*/, const RawAddress& remote_bda) {
                  if (instance) {
                    tBTM_STATUS encryption_status;
                    if (get_security_client_interface().BTM_IsEncrypted(remote_bda,
                                                                        BT_TRANSPORT_LE)) {
                      encryption_status = tBTM_STATUS::BTM_SUCCESS;
                    } else {
                      encryption_status = tBTM_STATUS::BTM_FAILED_ON_SECURITY;
                    }
                    instance->OnEncryptionComplete(remote_bda, encryption_status);
                  }
                },
        .p_cfg_mtu_cb =
                [](tCONN_ID conn_id, uint16_t mtu, tGATT_STATUS /*status*/) {
                  if (instance) {
                    instance->OnMtuChanged(conn_id, mtu);
                  }
                },
        .p_phy_update_cb =
                [](AppId /*app_id*/, tCONN_ID conn_id, uint8_t tx_phys, uint8_t rx_phys,
                   tGATT_STATUS status) {
                  if (instance) {
                    instance->OnPhyUpdate(conn_id, tx_phys, rx_phys, status);
                  }
                },
        .p_conn_update_cb =
                [](AppId /*app_id*/, tCONN_ID conn_id, uint16_t /*interval*/, uint16_t /*latency*/,
                   uint16_t /*timeout*/, tGATT_STATUS status) {
                  if (instance) {
                    instance->OnConnParameterUpdate(conn_id, status);
                  }
                },
        .p_subrate_chg_cb =
                [](AppId /*app_id*/, tCONN_ID conn_id, uint16_t /*subrate_factor*/,
                   uint16_t /*latency*/, uint16_t /*cont_num*/, uint16_t /*timeout*/,
                   tGATT_SUBRATE_MODE /*subrate_mode*/, tGATT_STATUS status) {
                  if (instance) {
                    instance->OnSubrateChanged(conn_id, status);
                  }
                },
};

class LeAudioAclClientCallbacksImpl : public acl_client_callback_s {
public:
  void on_acl_link_down(const RawAddress bd_addr,
      tBT_TRANSPORT transport) override {
    if (instance) {
      instance->AclLinkdownEvt(bd_addr, transport);
    }
  }

  void on_acl_link_up(const RawAddress bd_addr,
      tBT_TRANSPORT transport) override {
  }

  void on_acl_remote_features_complete(
      const RawAddress bd_addr) override {
  }

  void on_acl_role_change(const RawAddress bd_addr, hci_role_t new_role,
      tHCI_STATUS hci_status) override {
  }
};

LeAudioAclClientCallbacksImpl aclClientCallbacksImpl;

class LeAudioStateMachineHciCallbacksImpl : public CigCallbacks {
public:
  void OnCigEvent(uint8_t event, void* data) override {
    if (instance) {
      instance->IsoCigEventsCb(event, data);
    }
  }

  void OnCisEvent(uint8_t event, void* data) override {
    if (instance) {
      instance->IsoCisEventsCb(event, data);
    }
  }

  void OnSetupIsoDataPath(uint8_t status, uint16_t conn_handle, uint8_t cig_id) override {
    if (instance) {
      instance->IsoSetupIsoDataPathCb(status, conn_handle, cig_id);
    }
  }

  void OnRemoveIsoDataPath(uint8_t status, uint16_t conn_handle, uint8_t cig_id) override {
    if (instance) {
      instance->IsoRemoveIsoDataPathCb(status, conn_handle, cig_id);
    }
  }

  void OnIsoLinkQualityRead(uint16_t conn_handle, uint8_t cig_id, uint32_t tx_unacked_packets,
                            uint32_t tx_flushed_packets, uint32_t tx_last_subevent_packets,
                            uint32_t retransmitted_packets, uint32_t crc_error_packets,
                            uint32_t rx_unreceived_packets, uint32_t duplicate_packets) override {
    if (instance) {
      instance->IsoLinkQualityReadCb(conn_handle, cig_id, tx_unacked_packets, tx_flushed_packets,
                                     tx_last_subevent_packets, retransmitted_packets,
                                     crc_error_packets, rx_unreceived_packets, duplicate_packets);
    }
  }
};

LeAudioStateMachineHciCallbacksImpl stateMachineHciCallbacksImpl;

class LeAudioStateMachineVscHciCallbackImpl : public VscCallback {
public:
  void OnVscEvent(uint16_t delay, uint8_t mode, uint64_t bdAddr) override {
    if (instance) {
      instance->QhciVscEvt(delay, mode, bdAddr);
    }
  }
};

LeAudioStateMachineVscHciCallbackImpl stateMachineVscHciCallbackImpl;

class CallbacksImpl : public LeAudioGroupStateMachine::Callbacks {
public:
  uint8_t OnGetEnabledDirections(int group_id) override {
    if (instance) {
      return instance->getEnabledDirections(group_id);
    }
    return 0;
  }
  void OnStateMachineInvalidStatusCb(int group_id,
                                     StateMachineInvalidStatus invalid_state) override {
    do_in_main_thread(base::BindOnce(
            [](int group_id, StateMachineInvalidStatus invalid_state) {
              if (instance) {
                instance->OnStateMachineInvalidStatusCb(group_id, invalid_state);
              }
            },
            group_id, invalid_state));
  }

  void StatusReportCb(int group_id, GroupStreamStatus status) override {
    do_in_main_thread(base::BindOnce(
            [](int group_id, GroupStreamStatus status) {
              if (instance) {
                instance->OnStateMachineStatusReportCb(group_id, status);
              }
            },
            group_id, status));
  }

  void OnAbrTransitionInitiated(int group_id) override {
    log::debug("group_id: {}", group_id);
    do_in_main_thread(base::BindOnce(
            [](int group_id) {
              if (instance) {
                instance->OnAbrTransitionInitiated(group_id);
              }
            },
            group_id));
  }

  void OnStateTransitionTimeout(int group_id) override {
    do_in_main_thread(base::BindOnce(
            [](int group_id) {
              if (instance) {
                instance->OnLeAudioDeviceSetStateTimeout(group_id);
              }
            },
            group_id));
  }

  void OnUpdatedCisConfiguration(int group_id, uint8_t direction) override {
    do_in_main_thread(base::BindOnce(
            [](int group_id, uint8_t direction) {
              if (instance) {
                instance->OnUpdatedCisConfiguration(group_id, direction);
              }
            },
            group_id, direction));
  }

  void UpdateMetadataCb(AseState state, int cig_id, int cis_id,
       const std::vector<uint8_t>& data) override {
    if (instance) {
      instance->UpdateMetadataCb(state, cig_id, cis_id, data);
    }
  }

  void OnSetSenderStateRelease() override {
    if (instance) instance->OnSetSenderStateRelease();
  }

  void OnActiveConfigUpdatedWithUpdatePacketSeqNum(
          int group_id, uint16_t update_packet_sequence_number,
          std::optional<bluetooth::le_audio::types::BidirectionalPair<uint16_t>> updated_sdu)
          override {
    do_in_main_thread(base::BindOnce(
            [](int group_id, uint16_t update_packet_sequence_number,
               std::optional<bluetooth::le_audio::types::BidirectionalPair<uint16_t>> updated_sdu) {
              if (instance) {
                instance->OnActiveConfigUpdatedWithUpdatePacketSeqNum(
                        group_id, update_packet_sequence_number, updated_sdu);
              }
            },
            group_id, update_packet_sequence_number, updated_sdu));
  }

  void OnIsoConfigurationUpdateCompleted(int group_id) override {
    do_in_main_thread(base::BindOnce(
            [](int group_id) {
              if (instance) {
                instance->OnIsoConfigurationUpdateCompleted(group_id);
              }
            },
            group_id));
  }
};

CallbacksImpl stateMachineCallbacksImpl;

class SourceCallbacksImpl : public LeAudioSourceAudioHalClient::Callbacks {
public:
  void OnAudioDataReady(const std::vector<uint8_t>& data) override {
    if (instance) {
      instance->OnAudioDataReady(data);
    }
  }
  void OnAudioSuspend(void) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSourceSuspend();
    }
  }
  void OnAudioServerRestart(void) override {
    if (instance) {
      instance->OnLocalAudioServerRestart();
    }
  }

  void OnAudioResume(void) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSourceResume();
    }
  }

  void OnAudioMetadataUpdate(const std::vector<struct playback_track_metadata_v7>& source_metadata,
                             DsaMode dsa_mode) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSourceMetadataUpdate(source_metadata, dsa_mode);
    }
  }
};

class SinkCallbacksImpl : public LeAudioSinkAudioHalClient::Callbacks {
public:
  void OnAudioSuspend(void) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSinkSuspend();
    }
  }
  void OnAudioResume(void) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSinkResume();
    }
  }

  void OnAudioMetadataUpdate(const std::vector<record_track_metadata_v7>& sink_metadata) override {
    CRASH_IF_NOT_ON_MAIN_THREAD();
    if (instance) {
      instance->OnLocalAudioSinkMetadataUpdate(sink_metadata);
    }
  }
};

SourceCallbacksImpl audioSinkReceiverImpl;
SinkCallbacksImpl audioSourceReceiverImpl;

class DeviceGroupsCallbacksImpl : public DeviceGroupsCallbacks {
public:
  void OnGroupAdded(const RawAddress& address, const bluetooth::Uuid& uuid, int group_id) override {
    if (instance) {
      instance->OnGroupAddedCb(address, uuid, group_id);
    }
  }
  void OnGroupMemberAdded(const RawAddress& address, int group_id) override {
    if (instance) {
      instance->OnGroupMemberAddedCb(address, group_id);
    }
  }
  void OnGroupMemberRemoved(const RawAddress& address, int group_id) override {
    if (instance) {
      instance->OnGroupMemberRemovedCb(address, group_id);
    }
  }
  void OnGroupRemoved(const bluetooth::Uuid& /*uuid*/,
                      int /*group_id*/) override { /* to implement if needed */ }
  void OnGroupAddFromStorage(const RawAddress& /*address*/, const bluetooth::Uuid& /*uuid*/,
                             int /*group_id*/) override {
    /* to implement if needed */
  }
};

class DeviceGroupsCallbacksImpl;
DeviceGroupsCallbacksImpl deviceGroupsCallbacksImpl;

}  // namespace

void LeAudioClient::AddFromStorage(
        const RawAddress& addr, bool autoconnect, std::optional<int> sink_audio_location,
        std::optional<int> source_audio_location, int sink_supported_context_types,
        int source_supported_context_types, int ascs_feature_flags,
        const std::vector<uint8_t>& handles, const std::vector<uint8_t>& sink_pacs,
        const std::vector<uint8_t>& source_pacs, const std::vector<uint8_t>& ases,
        const std::vector<uint8_t>& gmap) {
  if (!instance) {
    log::error("Not initialized yet");
    return;
  }

  instance->AddFromStorage(addr, autoconnect, sink_audio_location, source_audio_location,
                           sink_supported_context_types, source_supported_context_types,
                           ascs_feature_flags, handles, sink_pacs, source_pacs, ases, gmap);
}

bool LeAudioClient::GetHandlesForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
  if (!instance) {
    log::error("Not initialized yet");
    return false;
  }

  return instance->GetHandlesForStorage(addr, out);
}

bool LeAudioClient::GetSinkPacsForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
  if (!instance) {
    log::error("Not initialized yet");
    return false;
  }

  return instance->GetSinkPacsForStorage(addr, out);
}

bool LeAudioClient::GetSourcePacsForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
  if (!instance) {
    log::error("Not initialized yet");
    return false;
  }

  return instance->GetSourcePacsForStorage(addr, out);
}

bool LeAudioClient::GetAsesForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
  if (!instance) {
    log::error("Not initialized yet");
    return false;
  }

  return instance->GetAsesForStorage(addr, out);
}

bool LeAudioClient::GetGmapForStorage(const RawAddress& addr, std::vector<uint8_t>& out) {
  if (!instance) {
    log::error("Not initialized yet");
    return false;
  }

  return instance->GetGmapForStorage(addr, out);
}

bool LeAudioClient::IsLeAudioClientRunning(void) { return instance != nullptr; }

bool LeAudioClient::IsLeAudioClientInStreaming(void) {
  if (!instance) {
    return false;
  }
  return instance->IsInStreaming();
}

bool LeAudioClient::IsLeAudioClientInIdle(void) {
  if (!instance) {
    return false;
  }
  return instance->IsInIdle();
}

LeAudioClient* LeAudioClient::Get() {
  log::assert_that(instance != nullptr, "assert failed: instance != nullptr");
  return instance;
}

/* Initializer of main le audio implementation class and its instance */
void LeAudioClient::Initialize(
        bluetooth::le_audio::LeAudioClientCallbacks* callbacks_,
        base::OnceCallback<bool()> hal_2_1_verifier,
        const std::vector<bluetooth::le_audio::btle_audio_codec_config_t>& offloading_preference) {
  std::scoped_lock<std::mutex> lock(instance_mutex);
  if (instance) {
    log::error("Already initialized");
    return;
  }

  if (!bluetooth::shim::GetController()->SupportsBleConnectedIsochronousStreamCentral() &&
      !bluetooth::shim::GetController()->SupportsBleConnectedIsochronousStreamPeripheral()) {
    log::error("Controller reports no ISO support. LeAudioClient Init aborted.");
    return;
  }

  log::assert_that(std::move(hal_2_1_verifier).Run(),
                   "LE Audio Client requires Bluetooth Audio HAL V2.1 at least. Either "
                   "disable LE Audio Profile, or update your HAL");

  IsoManager::GetInstance()->Start();

  audioSinkReceiver = &audioSinkReceiverImpl;
  audioSourceReceiver = &audioSourceReceiverImpl;
  stateMachineCallbacks = &stateMachineCallbacksImpl;
  stateMachineVscHciCallback = &stateMachineVscHciCallbackImpl;
  device_group_callbacks = &deviceGroupsCallbacksImpl;
  aclClientCallbacks = &aclClientCallbacksImpl;

  get_btm_client_interface().lifecycle.ACL_RegisterClient(aclClientCallbacks);

  iso_manager_callbacks = new IsoManagerCallbacks();
  iso_manager_callbacks->cig_callbacks = &stateMachineHciCallbacksImpl;

  instance = new LeAudioClientImpl(callbacks_, stateMachineCallbacks, iso_manager_callbacks);

  IsoManager::GetInstance()->RegisterVscCallback(stateMachineVscHciCallback);
  CodecManager::GetInstance()->Start(offloading_preference);
  ContentControlIdKeeper::GetInstance()->Start();
  ConfigIdManager::GetInstance()->Start();

  callbacks_->OnInitialized();

  auto cm = CodecManager::GetInstance();
  callbacks_->OnAudioLocalCodecCapabilities(cm->GetLocalAudioInputCodecCapa(),
                                            cm->GetLocalAudioOutputCodecCapa());

  if (GmapServer::IsGmapServerEnabled()) {
    std::bitset<8> UGG_feature = GmapServer::GetUGGFeature();

    auto input_capabilities = cm->GetLocalAudioOutputCodecCapa();
    for (auto& capa : input_capabilities) {
      if (capa.sample_rate == bluetooth::le_audio::LE_AUDIO_SAMPLE_RATE_INDEX_48000HZ) {
        UGG_feature |= static_cast<uint8_t>(
                bluetooth::gmap::UGGFeatureBitMask::NinetySixKbpsSourceFeatureSupport);
        break;
      }
    }

    auto output_capabilities = cm->GetLocalAudioOutputCodecCapa();
    for (auto& capa : output_capabilities) {
      if (capa.channel_count > bluetooth::le_audio::LE_AUDIO_CHANNEL_COUNT_INDEX_1) {
        UGG_feature |=
                static_cast<uint8_t>(bluetooth::gmap::UGGFeatureBitMask::MultiplexFeatureSupport);
        break;
      }
    }
    GmapServer::Initialize(UGG_feature);
  }
}

void LeAudioClient::DebugDump(int fd) {
  std::scoped_lock<std::mutex> lock(instance_mutex);
  DeviceGroups::DebugDump(fd);
  GmapServer::DebugDump(fd);
  bluetooth::le_audio::AudioContextTypeManager::DebugDump(fd);

  dprintf(fd, "LeAudio Manager:\n");
  if (instance) {
    instance->Dump(fd);
  } else {
    dprintf(fd, "  Not initialized\n");
  }

  LeAudioSinkAudioHalClient::DebugDump(fd);
  LeAudioSourceAudioHalClient::DebugDump(fd);
  IsoManager::GetInstance()->Dump(fd);
  LeAudioLogHistory::DebugDump(fd);
  dprintf(fd, "\n");
}

void LeAudioClient::Cleanup(void) {
  std::scoped_lock<std::mutex> lock(instance_mutex);
  if (!instance) {
    log::error("Not initialized");
    return;
  }

  get_btm_client_interface().lifecycle.ACL_UnregisterClient(aclClientCallbacks);
  aclClientCallbacks = nullptr;

  LeAudioClientImpl* ptr = instance;
  instance = nullptr;
  ptr->Cleanup();
  delete ptr;
  ptr = nullptr;

  CodecManager::GetInstance()->Stop();
  ContentControlIdKeeper::GetInstance()->Stop();
  ConfigIdManager::GetInstance()->Stop();
  LeAudioGroupStateMachine::Cleanup();
  bluetooth::le_audio::AudioContextTypeManager::Cleanup();

  if (!LeAudioBroadcaster::IsLeAudioBroadcasterRunning()) {
    IsoManager::GetInstance()->Stop();
  }

  bluetooth::le_audio::MetricsCollector::Get()->Flush();
}

bool LeAudioClient::RegisterIsoDataConsumer(LeAudioIsoDataCallback callback) {
  log::info("ISO data consumer changed");
  iso_data_callback = callback;
  return true;
}
