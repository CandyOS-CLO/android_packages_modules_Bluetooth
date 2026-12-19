/*
 * Copyright 2020 The Android Open Source Project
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
 *
 * Changes from Qualcomm Innovation Center, Inc. are provided under the following license:
 * Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define LOG_TAG "bt_shim_advertiser"

#include "le_advertising_manager.h"

#include <base/logging.h>
#include <base/strings/string_number_conversions.h>
#include <bluetooth/log.h>
#include <bluetooth/sysprop.h>
#include <bluetooth/types/address.h>
#include <com_android_bluetooth_flags.h>
#include <hardware/bluetooth.h>
#include <hardware/bt_gatt.h>

#include <vector>

#include "btif/include/btif_common.h"
#include "hci/le_advertising_manager.h"
#include "main/shim/entry.h"
#include "main/shim/helpers.h"
#include "main/shim/stack.h"
#include "stack/include/btm_log_history.h"
#include "stack/include/gap_api.h"
#include "stack/include/main_thread.h"
#include "utils.h"

using bluetooth::hci::Address;
using bluetooth::hci::AdvertiserAddressType;
using bluetooth::hci::GapData;
using bluetooth::shim::parse_gap_data;
using namespace bluetooth;

namespace bluetooth {
namespace shim {

class EncKeyMaterialInterfaceImpl : public EncKeyMaterialInterface,
                                    public bluetooth::hci::EncKeyMaterialCallback {
public:
  ~EncKeyMaterialInterfaceImpl() override {}
  void GetEncKeyMaterial() {
    log::info("in shim layer");
    bluetooth::shim::GetAdvertising()->GetEncKeyMaterial();
  }

  void Init() { bluetooth::shim::GetAdvertising()->RegisterEncKeyMaterialCallback(this); }

  void OnGetEncKeyMaterial(std::vector<uint8_t> temp, uint16_t attr_uuid) {
    tGAP_BLE_ATTR_VALUE* temp_attr = new tGAP_BLE_ATTR_VALUE;
    std::copy(temp.begin(), temp.begin() + 16, temp_attr->enc_key_material.session_key);
    std::copy(temp.begin() + 16, temp.end(), temp_attr->enc_key_material.init_vector);
    GAP_BleAttrDBUpdate(attr_uuid, temp_attr);
  }
};
}  // namespace shim
}  // namespace bluetooth

namespace {
constexpr char kBtmLogTag[] = "ADV";
}

class BleAdvertiserInterfaceImpl : public ::BleAdvertiserInterface,
                                   public bluetooth::hci::AdvertisingCallback {
public:
  ~BleAdvertiserInterfaceImpl() override {}
  const bool kEncryptedAdvertisingDataSupported = true;

  void Init(hci::LeAdvertisingManager* le_advertising_manager, os::Handler* handler) {
    le_advertising_manager_ = le_advertising_manager;
    handler_ = handler;
    // Register callback
    le_advertising_manager_->RegisterAdvertisingCallback(this);
  }

  // ::BleAdvertiserInterface
  void RegisterAdvertiser(AdvertiserStatusCallback cb) override {
    log::info("in shim layer");

    le_advertising_manager_->RegisterAdvertiser(handler_->BindOnce(
            [](::BleAdvertiserInterface::AdvertiserStatusCallback cb, uint8_t id,
               AdvertisingCallback::AdvertisingStatus status) {
              do_in_main_thread(base::BindOnce(
                      [](::BleAdvertiserInterface::AdvertiserStatusCallback cb, uint8_t id,
                         AdvertisingCallback::AdvertisingStatus status) {
                        std::move(cb).Run(id, static_cast<uint8_t>(status));
                      },
                      std::move(cb), id, status));
            },
            std::move(cb)));
  }

  // ::BleAdvertiserInterface
  void Unregister(uint8_t advertiser_id) override {
    log::info("in shim layer");
    le_advertising_manager_->RemoveAdvertiser(advertiser_id);
    int reg_id = le_advertising_manager_->GetAdvertiserRegId(advertiser_id);
    uint8_t app_id = is_native_advertiser(reg_id);
    // if registered by native client, remove the register id
    if (app_id != kAdvertiserClientIdJni) {
      native_reg_id_map_[app_id].erase(reg_id);
    }
    {
      std::lock_guard<std::mutex> lock(reg_callback_mutex_);
      reg_id_to_reg_callback_.erase(reg_id);
    }

    BTM_LogHistory(kBtmLogTag, RawAddress::kEmpty, "Le advert stopped",
                   std::format("advert_id:{}", advertiser_id));
  }

  // ::BleAdvertiserInterface
  void GetOwnAddress(uint8_t advertiser_id,
                     ::BleAdvertiserInterface::GetAddressCallback cb) override {
    log::info("in shim layer");
    address_callbacks_[advertiser_id] = jni_thread_wrapper(std::move(cb));
    le_advertising_manager_->GetOwnAddress(advertiser_id);
  }

  // ::BleAdvertiserInterface
  void SetParameters(uint8_t advertiser_id, ::AdvertiseParameters params,
                     ::BleAdvertiserInterface::SetParametersCallback /* cb */) override {
    log::info("in shim layer");
    bluetooth::hci::AdvertisingConfig config{};
    parse_parameter(config, params);
    le_advertising_manager_->SetParameters(advertiser_id, config);
  }

  // ::BleAdvertiserInterface
  void SetData(int advertiser_id, bool set_scan_rsp, std::vector<uint8_t> data,
               std::vector<uint8_t> data_encrypt, ::BleAdvertiserInterface::StatusCallback /* cb */) override {
    log::info("in shim layer");
    std::vector<GapData> advertising_data = {};
    parse_gap_data(data, advertising_data);

    if (!kEncryptedAdvertisingDataSupported) {
      le_advertising_manager_->SetData(advertiser_id, set_scan_rsp, advertising_data);
    } else {
      std::vector<GapData> advertising_data_encrypt = {};
      parse_gap_data(data_encrypt, advertising_data_encrypt);
      le_advertising_manager_->SetData(advertiser_id, set_scan_rsp, advertising_data,
                                       advertising_data_encrypt);
    }
  }

  // ::BleAdvertiserInterface
  void Enable(uint8_t advertiser_id, bool enable, ::BleAdvertiserInterface::StatusCallback /* cb */,
              uint16_t duration, uint8_t maxExtAdvEvents,
              ::BleAdvertiserInterface::StatusCallback /* timeout_cb */) override {
    log::info("in shim layer");
    le_advertising_manager_->EnableAdvertiser(advertiser_id, enable, duration, maxExtAdvEvents);
  }

  // nobody use this function
  // ::BleAdvertiserInterface
  void StartAdvertising(uint8_t advertiser_id, ::BleAdvertiserInterface::StatusCallback cb,
                        ::AdvertiseParameters params, std::vector<uint8_t> advertise_data,
                        std::vector<uint8_t> scan_response_data, int timeout_s,
                        ::BleAdvertiserInterface::StatusCallback timeout_cb) override {
    log::info("in shim layer");

    bluetooth::hci::AdvertisingConfig config{};
    parse_parameter(config, params);

    parse_gap_data(advertise_data, config.advertisement);
    parse_gap_data(scan_response_data, config.scan_response);

    le_advertising_manager_->StartAdvertising(advertiser_id, config, timeout_s * 100, cb,
                                              timeout_cb, handler_);
  }

  // ::BleAdvertiserInterface
  void StartAdvertisingSet(
          uint8_t app_id, int reg_id,
          ::BleAdvertiserInterface::AdvertisingSetStartedCallback register_cb,
          ::AdvertiseParameters params, std::vector<uint8_t> advertise_data,
          std::vector<uint8_t> advertise_data_enc, std::vector<uint8_t> scan_response_data,
          std::vector<uint8_t> scan_response_data_enc,
          ::PeriodicAdvertisingParameters periodic_params, std::vector<uint8_t> periodic_data,
          std::vector<uint8_t> periodic_data_enc, uint16_t duration, uint8_t maxExtAdvEvents,
          std::vector<uint8_t> enc_key_value,
          ::BleAdvertiserInterface::AdvertiserStatusCallback /* timeout_cb */) override {
    log::info("in shim layer");

    bluetooth::hci::AdvertisingConfig config{};
    parse_parameter(config, params);
    parse_periodic_advertising_parameter(config.periodic_advertising_parameters, periodic_params);

    parse_gap_data(advertise_data, config.advertisement);
    parse_gap_data(scan_response_data, config.scan_response);
    parse_gap_data(periodic_data, config.periodic_data);

    if (kEncryptedAdvertisingDataSupported) {
      config.enc_key_value = enc_key_value;
      parse_gap_data(advertise_data_enc, config.advertisement_enc);
      parse_gap_data(scan_response_data_enc, config.scan_response_enc);
      parse_gap_data(periodic_data_enc, config.periodic_data_enc);
    }

    // if registered by native client, add the register id
    if (app_id != kAdvertiserClientIdJni) {
      native_reg_id_map_[app_id].insert(reg_id);
    }

    {
      std::lock_guard<std::mutex> lock(reg_callback_mutex_);
      if (!reg_id_to_reg_callback_.insert_or_assign(reg_id, register_cb).second) {
        log::warn("reg_id {} is already in the reg_id_to_reg_callback map!", reg_id);
      }
    }

    le_advertising_manager_->ExtendedCreateAdvertiser(app_id, reg_id, config, duration,
                                                      maxExtAdvEvents, handler_);

    log::info("create advertising set, app_id:{}, reg_id:{}", app_id, reg_id);
    BTM_LogHistory(kBtmLogTag, RawAddress::kEmpty, "Le advert started",
                   std::format("reg_id:{}", reg_id));

    return;
  }

  // ::BleAdvertiserInterface
  void SetPeriodicAdvertisingParameters(
          int advertiser_id, ::PeriodicAdvertisingParameters periodic_params,
          ::BleAdvertiserInterface::StatusCallback /* cb */) override {
    log::info("in shim layer");
    bluetooth::hci::PeriodicAdvertisingParameters parameters;
    parameters.max_interval = periodic_params.max_interval;
    parameters.min_interval = periodic_params.min_interval;
    parameters.properties = periodic_params.periodic_advertising_properties;
    le_advertising_manager_->SetPeriodicParameters(advertiser_id, parameters);
  }

  // ::BleAdvertiserInterface
  void SetPeriodicAdvertisingData(int advertiser_id, std::vector<uint8_t> data,
                                  std::vector<uint8_t> data_encrypt,
                                  ::BleAdvertiserInterface::StatusCallback /* cb */) override {
    log::info("in shim layer");
    std::vector<GapData> advertising_data = {};
    parse_gap_data(data, advertising_data);

    std::vector<GapData> advertising_data_encrypt = {};
    parse_gap_data(data_encrypt, advertising_data_encrypt);
    le_advertising_manager_->SetPeriodicData(advertiser_id, advertising_data,
                                             advertising_data_encrypt);
  }

  // ::BleAdvertiserInterface
  void SetPeriodicAdvertisingEnable(int advertiser_id, bool enable, bool include_adi,
                                    ::BleAdvertiserInterface::StatusCallback /* cb */) override {
    log::info("in shim layer");
    le_advertising_manager_->EnablePeriodicAdvertising(advertiser_id, enable, include_adi);
  }

  // ::BleAdvertiserInterface
  void RegisterCallbacks(::AdvertisingCallbacks* callbacks) override {
    advertising_callbacks_ = callbacks;
  }

  // ::BleAdvertiserInterface
  void RegisterCallbacksNative(::AdvertisingCallbacks* callbacks, uint8_t app_id) override {
    native_adv_callbacks_map_[app_id] = callbacks;
  }

  // bluetooth::hci::AdvertisingCallback
  void OnAdvertisingSetStarted(int reg_id, uint8_t advertiser_id, int8_t tx_power,
                               AdvertisingCallback::AdvertisingStatus status) override {
    if (status != AdvertisingCallback::AdvertisingStatus::SUCCESS) {
      log::warn("Failed to start advertiser {}. Removing it.", advertiser_id);
      le_advertising_manager_->RemoveAdvertiser(advertiser_id);
    }

    uint8_t app_id = is_native_advertiser(reg_id);

    if (status != AdvertisingCallback::AdvertisingStatus::SUCCESS) {
      log::info("Status is invalid, reset advertiser id: {}", advertiser_id);
      le_advertising_manager_->ResetAdvertiser(advertiser_id);
    }
    if (app_id != kAdvertiserClientIdJni) {
      // Invoke callback for native client
      do_in_main_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingSetStarted,
                                       base::Unretained(native_adv_callbacks_map_[app_id]), reg_id,
                                       advertiser_id, tx_power, status));
      return;
    }

    {
      std::lock_guard<std::mutex> lock(reg_callback_mutex_);
      if (reg_id_to_reg_callback_.contains(reg_id)) {
        do_in_jni_thread(
                base::BindOnce(reg_id_to_reg_callback_[reg_id], advertiser_id, tx_power, status));
        reg_id_to_reg_callback_.erase(reg_id);
      }
    }

    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingSetStarted,
                                    base::Unretained(advertising_callbacks_), reg_id, advertiser_id,
                                    tx_power, status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnAdvertisingEnabled(uint8_t advertiser_id, bool enable,
                            AdvertisingCallback::AdvertisingStatus status) override {
    int reg_id = le_advertising_manager_->GetAdvertiserRegId(advertiser_id);
    uint8_t app_id = is_native_advertiser(reg_id);
    if (app_id != kAdvertiserClientIdJni) {
      // Invoke callback for native client
      do_in_main_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingEnabled,
                                       base::Unretained(native_adv_callbacks_map_[app_id]),
                                       advertiser_id, enable, status));
      return;
    }
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingEnabled,
                                    base::Unretained(advertising_callbacks_), advertiser_id, enable,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnAdvertisingDataSet(uint8_t advertiser_id,
                            AdvertisingCallback::AdvertisingStatus status) override {
    int reg_id = le_advertising_manager_->GetAdvertiserRegId(advertiser_id);
    uint8_t app_id = is_native_advertiser(reg_id);
    if (app_id != kAdvertiserClientIdJni) {
      // Invoke callback for native client
      do_in_main_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingDataSet,
                                       base::Unretained(native_adv_callbacks_map_[app_id]),
                                       advertiser_id, status));
      return;
    }
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingDataSet,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnScanResponseDataSet(uint8_t advertiser_id,
                             AdvertisingCallback::AdvertisingStatus status) override {
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnScanResponseDataSet,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnAdvertisingParametersUpdated(uint8_t advertiser_id, int8_t tx_power,
                                      AdvertisingCallback::AdvertisingStatus status) override {
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnAdvertisingParametersUpdated,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    tx_power, status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnPeriodicAdvertisingParametersUpdated(
          uint8_t advertiser_id, AdvertisingCallback::AdvertisingStatus status) override {
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnPeriodicAdvertisingParametersUpdated,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnPeriodicAdvertisingDataSet(uint8_t advertiser_id,
                                    AdvertisingCallback::AdvertisingStatus status) override {
    int reg_id = le_advertising_manager_->GetAdvertiserRegId(advertiser_id);
    uint8_t app_id = is_native_advertiser(reg_id);
    if (app_id != kAdvertiserClientIdJni) {
      // Invoke callback for native client
      do_in_main_thread(base::BindOnce(&::AdvertisingCallbacks::OnPeriodicAdvertisingDataSet,
                                       base::Unretained(native_adv_callbacks_map_[app_id]),
                                       advertiser_id, status));
      return;
    }
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnPeriodicAdvertisingDataSet,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnPeriodicAdvertisingEnabled(uint8_t advertiser_id, bool enable,
                                    AdvertisingCallback::AdvertisingStatus status) override {
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnPeriodicAdvertisingEnabled,
                                    base::Unretained(advertising_callbacks_), advertiser_id, enable,
                                    status));
  }

  // bluetooth::hci::AdvertisingCallback
  void OnOwnAddressRead(uint8_t advertiser_id, uint8_t address_type, Address address) override {
    RawAddress raw_address = bluetooth::ToRawAddress(address);
    auto cb_iter = address_callbacks_.find(advertiser_id);
    if (cb_iter != address_callbacks_.end()) {
      std::move(cb_iter->second).Run(address_type, raw_address);
      address_callbacks_.erase(cb_iter);
      return;
    }
    do_in_jni_thread(base::BindOnce(&::AdvertisingCallbacks::OnOwnAddressRead,
                                    base::Unretained(advertising_callbacks_), advertiser_id,
                                    address_type, raw_address));
  }

  void CreateBIG(int advertiser_id, CreateBIGParameters create_big_params, CreateBIGCallback cb) {}

  void TerminateBIG(int advertiser_id, int big_handle, int reason, TerminateBIGCallback cb) {}

  ::AdvertisingCallbacks* advertising_callbacks_;
  std::map<uint8_t, AdvertisingCallbacks*> native_adv_callbacks_map_;

private:
  // Convert ble advertising parameters into implemented configuration parameters
  void parse_parameter(bluetooth::hci::AdvertisingConfig& config, ::AdvertiseParameters params) {
    config.connectable = params.advertising_event_properties & 0x01;
    config.scannable = params.advertising_event_properties & 0x02;
    config.directed = params.advertising_event_properties & 0x04;
    config.high_duty_cycle = params.advertising_event_properties & 0x08;
    config.legacy_pdus = params.advertising_event_properties & 0x10;
    config.anonymous = params.advertising_event_properties & 0x20;
    config.include_tx_power = params.advertising_event_properties & 0x40;
    config.discoverable = params.discoverable;
    config.interval_min = params.min_interval;
    config.interval_max = params.max_interval;
    config.channel_map = params.channel_map;
    // If persist.vendor.qcom.bluetooth.max_tx_power is set, use it, else use value from app params
    auto max_tx_power = os::GetSystemProperty("persist.vendor.qcom.bluetooth.max_tx_power");
    int max_tx_power_dbm = max_tx_power ? atoi(max_tx_power->c_str()) : 0;
    config.tx_power = max_tx_power_dbm != 0 ? max_tx_power_dbm : params.tx_power;
    log::warn("config tx power set to : {}", config.tx_power);
    config.use_le_coded_phy = params.primary_advertising_phy == 0x03;
    config.secondary_advertising_phy =
            static_cast<bluetooth::hci::SecondaryPhyType>(params.secondary_advertising_phy);
    config.enable_scan_request_notifications =
            static_cast<bluetooth::hci::Enable>(params.scan_request_notification_enable);
    config.peer_address = params.peer_address;
    // Matching the ADDRESS_TYPE_* enums from Java
    switch (params.own_address_type) {
      case -1:
        config.requested_advertiser_address_type = AdvertiserAddressType::RESOLVABLE_RANDOM;
        break;
      case 0:
        config.requested_advertiser_address_type = AdvertiserAddressType::PUBLIC;
        break;
      case 1:
        config.requested_advertiser_address_type = AdvertiserAddressType::RESOLVABLE_RANDOM;
        break;
      case 2:
        config.requested_advertiser_address_type = AdvertiserAddressType::NONRESOLVABLE_RANDOM;
        break;
      default:
        log::error("Received unexpected address type: {}", params.own_address_type);
        config.requested_advertiser_address_type = AdvertiserAddressType::RESOLVABLE_RANDOM;
    }
    switch (params.peer_address_type) {
      case 0:
        config.peer_address_type =
                bluetooth::hci::PeerAddressType::PUBLIC_DEVICE_OR_IDENTITY_ADDRESS;
        break;
      case 1:
        config.peer_address_type =
                bluetooth::hci::PeerAddressType::RANDOM_DEVICE_OR_IDENTITY_ADDRESS;
        break;
      default:
        log::error("Received unexpected peer address type: {}", params.peer_address_type);
    }
  }

  // Convert ble periodic advertising parameters into implemented configuration parameters
  void parse_periodic_advertising_parameter(bluetooth::hci::PeriodicAdvertisingParameters& config,
                                            ::PeriodicAdvertisingParameters periodic_params) {
    config.max_interval = periodic_params.max_interval;
    config.min_interval = periodic_params.min_interval;
    config.properties = periodic_params.periodic_advertising_properties;
    config.enable = periodic_params.enable;
    config.include_adi = periodic_params.include_adi;
  }

  uint8_t is_native_advertiser(int reg_id) {
    // Return client id if it's native advertiser, otherwise return jni id as
    // default
    for (auto const& entry : native_adv_callbacks_map_) {
      if (native_reg_id_map_[entry.first].count(reg_id)) {
        return entry.first;
      }
    }
    return kAdvertiserClientIdJni;
  }

  std::map<uint8_t, ::BleAdvertiserInterface::GetAddressCallback> address_callbacks_;
  std::map<uint8_t, std::set<int>> native_reg_id_map_;

  std::mutex reg_callback_mutex_;
  std::map<uint8_t, ::BleAdvertiserInterface::AdvertisingSetStartedCallback> reg_id_to_reg_callback_
          GUARDED_BY(reg_callback_mutex_);
  hci::LeAdvertisingManager* le_advertising_manager_ = nullptr;
  os::Handler* handler_ = nullptr;
};

::BleAdvertiserInterface* bluetooth::shim::get_ble_advertiser_instance() {
  static BleAdvertiserInterfaceImpl* bt_le_advertiser_instance = nullptr;
  if (bt_le_advertiser_instance == nullptr) {
    bt_le_advertiser_instance = new BleAdvertiserInterfaceImpl();
  }
  return bt_le_advertiser_instance;
}

void bluetooth::shim::init_advertising_manager(hci::LeAdvertisingManager* le_advertising_manager,
                                               os::Handler* handler) {
  static_cast<BleAdvertiserInterfaceImpl*>(bluetooth::shim::get_ble_advertiser_instance())
          ->Init(le_advertising_manager, handler);
}

bluetooth::shim::EncKeyMaterialInterface* enc_key_material_instance = nullptr;

bluetooth::shim::EncKeyMaterialInterface* bluetooth::shim::get_enc_key_material_instance() {
  if (enc_key_material_instance == nullptr) {
    enc_key_material_instance = new bluetooth::shim::EncKeyMaterialInterfaceImpl();
  }
  return enc_key_material_instance;
}
void bluetooth::shim::init_enc_key_material_manager() {
  static_cast<bluetooth::shim::EncKeyMaterialInterface*>(
          bluetooth::shim::get_enc_key_material_instance())
          ->Init();
}
