/*
 * Copyright 2022 The Android Open Source Project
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

#include "a2dp_encoding.h"

#include <base/logging.h>
#include <vector>

#include "aidl/a2dp/a2dp_encoding_aidl.h"
#include "hal_version_manager.h"
#include "hardware/bt_av.h"
#include "hidl/a2dp_encoding_hidl.h"
#include "qti_hidl/a2dp_encoding_qti.h"

namespace bluetooth {
namespace audio {
namespace a2dp {

std::string ahal_codec_configuration::ToString() const {
  std::string result_string;
  auto out = std::back_inserter(result_string);

  std::format_to(out,
                 "ahal_codec_configuration: {{\n"
                 "  codec_id: {{ {} }}\n"
                 "  codec_config: {{ {} }}\n"
                 "  peer_mtu: {}\n"
                 "  preferred_encoding_interval_us: {}\n"
                 "  codec_bitrate: {}\n",
                 ::bluetooth::a2dp::CodecIdToString(codec_id), codec_config.ToString(), peer_mtu,
                 preferred_encoding_interval_us, codec_bitrate);

  std::format_to(out, "  codec_specific_information_elements: [\n    ");

  for (size_t i = 0; i < AVDT_CODEC_SIZE; ++i) {
    std::format_to(out, "0x{:02x}",
                   static_cast<unsigned int>(codec_specific_information_elements[i]));
    if (i < AVDT_CODEC_SIZE - 1) {
      std::format_to(out, ", ");
      if ((i + 1) % 8 == 0) {
        std::format_to(out, "\n    ");
      }
    }
  }

  std::format_to(out, "\n  ]");
  std::format_to(out, "\n}}");

  return result_string;
}

bool is_aidl_enabled() {
  return HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL &&
         aidl::a2dp::is_hal_enabled();
}

bool is_offload_session_unknown() {
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    return hidl::a2dp::is_hal_2_0_offloading_session_unknown();
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::is_hal_2_0_offloading_session_unknown();
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    return qti_hidl::a2dp::is_hal_2_0_offloading_session_unknown();
  }
  return false;
}

// Initialize BluetoothAudio HAL: openProvider
bool init(bluetooth::common::MessageLoopThread* message_loop,
          bluetooth::audio::a2dp::StreamCallbacks const* stream_callbacks, bool offload_enabled,
          bool offload_v2_supported,
          const std::vector<btav_a2dp_codec_config_t>& offloading_preference) {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    return hidl::a2dp::init(message_loop, stream_callbacks, offload_enabled, offloading_preference);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::init(message_loop, stream_callbacks, offload_enabled, offload_v2_supported,
                            offloading_preference);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl init";
    return qti_hidl::a2dp::init(message_loop);
  }
  return false;
}

// Initialize BluetoothAudio HAL for decoding session
bool init_decoder(bluetooth::audio::a2dp::StreamCallbacks const* stream_callbacks,
                  bool offload_enabled) {
  if (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::init_decoder(stream_callbacks, offload_enabled);
  }
  return false;
}

// Clean up BluetoothAudio HAL
void cleanup() {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::cleanup();
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::cleanup();
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl cleanup";
    qti_hidl::a2dp::cleanup();
  }
  return;
}

// Set up the codec into BluetoothAudio HAL
SetupCodecStatus setup_codec(const ahal_codec_configuration& config) {
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    return hidl::a2dp::setup_codec(config);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::setup_codec(config);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl setup_codec";
    if (!qti_hidl::a2dp::setup_codec()) {
      return SetupCodecStatus::FAILURE;
    }
    return qti_hidl::a2dp::is_hal_2_0_offloading() ? SetupCodecStatus::OFFLOAD_ENCODING_V1
                                                   : SetupCodecStatus::SOFTWARE_ENCODING;
  }
  return SetupCodecStatus::FAILURE;
}

// Send command to the BluetoothAudio HAL: StartSession, EndSession,
// StreamStarted, StreamSuspended
void start_session() {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::start_session();
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::start_session();
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl start_session";
    qti_hidl::a2dp::start_session();
  }
  return;
}

void end_session() {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::end_session();
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::end_session();
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl end_session";
    qti_hidl::a2dp::end_session();
  }
  return;
}

void ack_stream_started(Status status) {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::ack_stream_started(status);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::ack_stream_started(status);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl ack_stream_started";
    qti_hidl::a2dp::ack_stream_started(status);
  }
  return;
}

void ack_stream_suspended(Status status) {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::ack_stream_suspended(status);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::ack_stream_suspended(status);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl ack_stream_suspended";
    qti_hidl::a2dp::ack_stream_suspended(status);
  }
  return;
}

// Read from the FMQ of BluetoothAudio HAL
size_t read(uint8_t* p_buf, uint32_t len) {
  VLOG(2) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    return hidl::a2dp::read(p_buf, len);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::read(p_buf, len);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    VLOG(2) << __func__ << ": qti_hidl read";
    return qti_hidl::a2dp::read(p_buf, len);
  }
  return 0;
}

// Clear the audio FMQ.
void flush_source() {
  if (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::flush_source();
    return;
  }
  aidl::a2dp::flush_source();
}

// Update A2DP delay report to BluetoothAudio HAL
void set_remote_delay(uint16_t delay_report) {
  LOG(INFO) << __func__;
  const auto transport = HalVersionManager::GetHalTransport();
  if (transport == BluetoothAudioHalTransport::HIDL) {
    hidl::a2dp::set_remote_delay(delay_report);
  } else if (transport == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::set_remote_delay(delay_report);
  } else if (transport == BluetoothAudioHalTransport::QTI_HIDL) {
    LOG(INFO) << __func__ << ": qti_hidl set_remote_delay";
    qti_hidl::a2dp::set_remote_delay(delay_report);
  }
  return;
}

// Set low latency buffer mode allowed or disallowed
void set_audio_low_latency_mode_allowed(bool allowed) {
  LOG(INFO) << __func__;
  if (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL) {
    aidl::a2dp::set_low_latency_mode_allowed(allowed);
  }
}

namespace provider {

// Query the codec selection fromt the audio HAL.
// The HAL is expected to pick the best audio configuration based on the
// discovered remote SEPs.
std::optional<a2dp_configuration> get_a2dp_configuration(
        RawAddress peer_address, std::vector<a2dp_remote_capabilities> const& remote_seps,
        btav_a2dp_codec_config_t const& user_preferences,
        std::optional<::bluetooth::a2dp::CodecId> user_preferred_codec_id, bool is_source) {
  return (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL)
                 ? aidl::a2dp::provider::get_a2dp_configuration(peer_address, remote_seps,
                                                                user_preferences,
                                                                user_preferred_codec_id, is_source)
                 : std::nullopt;
}

// Query the codec parameters from the audio HAL.
// The HAL performs a two part validation:
//  - check if the configuration is valid
//  - check if the configuration is supported by the audio provider
// In case any of these checks fails, the corresponding A2DP
// status is returned. If the configuration is valid and supported,
// A2DP_OK is returned.
tA2DP_STATUS parse_a2dp_configuration(::bluetooth::a2dp::CodecId codec_id,
                                      const uint8_t* codec_info,
                                      btav_a2dp_codec_config_t* codec_parameters,
                                      std::vector<uint8_t>* vendor_specific_parameters) {
  return (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL)
                 ? aidl::a2dp::provider::parse_a2dp_configuration(
                           codec_id, codec_info, codec_parameters, vendor_specific_parameters)
                 : A2DP_FAIL;
}

}  // namespace provider

std::optional<btav_a2dp_hal_provider_info_t> get_provider_info() {
  return (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL)
                 ? aidl::a2dp::get_provider_info()
                 : std::nullopt;
}

btav_a2dp_codec_sample_rate_t get_supported_pcm_sample_rates() {
  if (HalVersionManager::GetHalTransport() == BluetoothAudioHalTransport::AIDL) {
    return aidl::a2dp::get_supported_pcm_sample_rates();
  }
  return hidl::a2dp::get_supported_pcm_sample_rates();
}

}  // namespace a2dp
}  // namespace audio
}  // namespace bluetooth
