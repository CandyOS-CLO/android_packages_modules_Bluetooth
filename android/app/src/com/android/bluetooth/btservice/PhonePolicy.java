/*
 * Copyright (C) 2017 The Android Open Source Project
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

package com.android.bluetooth.btservice;

import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_ALLOWED;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_FORBIDDEN;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTING;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTING;
import static android.bluetooth.BluetoothProfile.getConnectionStateName;
import static android.bluetooth.BluetoothProfile.getProfileName;

import static com.android.bluetooth.Util.isDualModeAudioEnabled;
import static com.android.bluetooth.btservice.BondStateMachine.bondStateToString;

import static java.util.Objects.requireNonNull;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.State;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemProperties;
import android.util.Log;

import com.android.bluetooth.Util;
import com.android.bluetooth.flags.Flags;
import com.android.bluetooth.hap.HapClientService;
import com.android.bluetooth.profile.ConnectableProfile;
import com.android.bluetooth.sap.SapService;
import com.android.bluetooth.storage.BluetoothStorageManager;
import com.android.internal.annotations.VisibleForTesting;

import java.time.Duration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;

// Describes the phone policy
//
// Policies are usually governed by outside events that may warrant an action. We talk about various
// events and the resulting outcome from this policy:
//
// 1. Adapter turned ON: At this point we will try to auto-connect the (device, profile) pairs which
// have PRIORITY_AUTO_CONNECT. The fact that we *only* auto-connect Headset and A2DP is something
// that is hardcoded and specific to phone policy (see autoConnect() function)
// 2. When the profile connection-state changes: At this point if a new profile gets CONNECTED we
// will try to connect other profiles on the same device. This is to avoid collision if devices
// somehow end up trying to connect at same time or general connection issues.
public class PhonePolicy implements AdapterService.BluetoothStateCallback {
    private static final String TAG = Util.BT_PREFIX + PhonePolicy.class.getSimpleName();

    private static final int MESSAGE_AUTO_CONNECT_PROFILES = 50;

    @VisibleForTesting
    static final String AUTO_CONNECT_PROFILES_PROPERTY = "bluetooth.auto_connect_profiles.enabled";

    @VisibleForTesting static final Duration CONNECT_OTHER_PROFILES_TIMEOUT = Duration.ofSeconds(6);

    private static final Duration CONNECT_OTHER_PROFILES_TIMEOUT_DELAYED = Duration.ofSeconds(10);
    private static final Duration CONNECT_OTHER_PROFILES_REDUCED_TIMEOUT_DELAYED = Duration.ofSeconds(2);
    private static final Duration AUTO_CONNECT_PROFILES_TIMEOUT_DELAYED = Duration.ofMillis(500);

    // Number of HFP connect/disconnect flaps (CONNECTED then dropped while the device stays
    // otherwise connected) tolerated before PhonePolicy stops auto-reconnecting HFP for the
    // device this session. Guards against an endless HFP/RFCOMM reconnect loop with carkits
    // that accept A2DP but immediately tear down the HFP SLC.
    private static final int MAX_HFP_CONN_RETRY_COUNT = 2;

    private static final int DELAY_A2DP_SLEEP_MILLIS = 100;

    private final BluetoothStorageManager mStorage;
    private final AdapterService mAdapterService;
    private final Handler mHandler;
    private final Set<BluetoothDevice> mHeadsetRetrySet = new HashSet<>();
    private final Set<BluetoothDevice> mA2dpRetrySet = new HashSet<>();
    private final Set<BluetoothDevice> mConnectOtherProfilesDeviceSet = new HashSet<>();
    // Per-device count of HFP connections that came up and were then torn down (typically by
    // the remote) within the same session. Some carkits accept A2DP but immediately close the
    // HFP SLC; once this reaches MAX_HFP_CONN_RETRY_COUNT PhonePolicy stops auto-reconnecting HFP so it
    // does not loop forever while A2DP stays up. Cleared when the device fully disconnects.
    private final Map<BluetoothDevice, Integer> mHeadsetFlapCount = new HashMap<>();

    @VisibleForTesting boolean mAutoConnectProfilesEnabled;

    PhonePolicy(AdapterService adapterService, Looper looper, BluetoothStorageManager storage) {
        mAdapterService = adapterService;
        mStorage = requireNonNull(storage);
        mHandler = new Handler(looper);
        mAutoConnectProfilesEnabled =
                SystemProperties.getBoolean(AUTO_CONNECT_PROFILES_PROPERTY, false);
        mAdapterService.registerBluetoothStateCallback(mHandler::post, this);
    }

    @Override
    public void onBluetoothStateChange(int prevState, int newState) {
        if (newState != State.ON) {
            // Only act if the adapter has actually changed state from non-ON to ON.
            return;
        }
        resetStates();
        autoConnect();
    }


    private boolean interopMatch(InteropUtil.InteropFeature feature, BluetoothDevice device) {
        return device != null && mAdapterService.interopMatchDevice(feature, device);
    }

    public void profileConnectionStateChanged(
            int profile, BluetoothDevice device, int fromState, int toState) {
        if (profile != BluetoothProfile.A2DP
                && profile != BluetoothProfile.HEADSET
                && profile != BluetoothProfile.LE_AUDIO
                && profile != BluetoothProfile.CSIP_SET_COORDINATOR
                && profile != BluetoothProfile.VOLUME_CONTROL) {
            return;
        }
        mHandler.post(() -> processProfileStateChanged(profile, device, fromState, toState));
    }

    /**
     * Called when active state of audio profiles changed
     *
     * @param profile The Bluetooth profile of which active state changed
     * @param device The device currently activated. {@code null} if no A2DP device activated
     */
    public void profileActiveDeviceChanged(int profile, BluetoothDevice device) {
        mHandler.post(() -> processActiveDeviceChanged(device, profile));
    }

    public void cleanup() {
        mAdapterService.unregisterBluetoothStateCallback(this);
        resetStates();
    }

    private void disconnectSapOnOtherDevice(BluetoothDevice connectingDevice) {
        if (!Flags.disconnectSapOnOtherDeviceConnection()) {
            return;
        }
        Optional<SapService> sapServiceOpt = mAdapterService.getProfileManager().getSap();
        if (!sapServiceOpt.isPresent()) {
            return;
        }

        SapService sapService = sapServiceOpt.get();
        for (BluetoothDevice sapDevice : sapService.getConnectedDevices()) {
            if (sapDevice.equals(connectingDevice)) {
                continue;
            }

            Log.i(
                    TAG,
                    "Disconnecting SAP from "
                            + sapDevice
                            + " due to connection on "
                            + connectingDevice);
            sapService.disconnect(sapDevice);
        }
    }

    private void processProfileStateChanged(
            int profile, BluetoothDevice device, int prevState, int nextState) {
        Log.d(
                TAG,
                ("processProfileStateChanged(" + getProfileName(profile) + ", " + device + "): ")
                        + getConnectionStateName(prevState)
                        + "->"
                        + getConnectionStateName(nextState));
        if (nextState == STATE_CONNECTED) {
            switch (profile) {
                case BluetoothProfile.A2DP -> mA2dpRetrySet.remove(device);
                case BluetoothProfile.HEADSET -> {
                    mHeadsetRetrySet.remove(device);
                    disconnectSapOnOtherDevice(device);
                }
                case BluetoothProfile.LE_AUDIO -> disconnectSapOnOtherDevice(device);
                default -> {} // Nothing to do
            }

            if (profile == BluetoothProfile.HEADSET && device != null &&
                    mAdapterService.interopMatchDevice(
                    InteropUtil.InteropFeature.INTEROP_SUPPRESS_A2DP_AUTO_CONNECT,
                    device)) {
                Log.d(TAG,"fix to suppress auto a2dp when HFP is connected in some carkit");
            } else {
                connectOtherProfile(device);
            }
        } else if (nextState == STATE_DISCONNECTED) {
            if (profile == BluetoothProfile.HEADSET
                    && prevState == STATE_DISCONNECTING
                    && device != null) {
                // HFP was connected and then torn down (DISCONNECTING->DISCONNECTED; typically
                // the remote closes the SLC), as opposed to a connect attempt that never reached
                // CONNECTED (CONNECTING->DISCONNECTED). Count these flaps; some carkits accept
                // A2DP but immediately tear down HFP. Once the count reaches MAX_HFP_CONN_RETRY_COUNT,
                // processConnectOtherProfiles stops retrying HFP so PhonePolicy does not loop
                // forever while A2DP stays connected.
                mHeadsetFlapCount.merge(device, 1, Integer::sum);
            }
            if (prevState == STATE_CONNECTING || prevState == STATE_DISCONNECTING) {
                if (profile == BluetoothProfile.A2DP
                        || profile == BluetoothProfile.HEADSET
                        || profile == BluetoothProfile.LE_AUDIO) {
                    mStorage.onDeviceDisconnected(device, profile);
                }
            }
            if (profile == BluetoothProfile.A2DP
                    && prevState == STATE_DISCONNECTING
                    && mConnectOtherProfilesDeviceSet.contains(device)) {
                // A2DP disconnected while a connectOtherProfile timer (triggered by this same
                // A2DP connection) is still pending. Suppress the retry to avoid reconnecting
                // a profile the remote just closed.
                Log.d(TAG, "processProfileStateChanged: suppress A2DP retry, "
                        + "A2DP disconnected while connectOtherProfile timer is pending");
                mA2dpRetrySet.add(device);
            }
            if (Flags.a2dpSelfReconnectionLoop()
                    && mConnectOtherProfilesDeviceSet.contains(device)) {
                // If connectOtherProfiles is scheduled to execute following a profile connection,
                // prevent a re-connection to the disconnected profile that might otherwise trigger
                // a re-connection loop.
                switch (profile) {
                    case BluetoothProfile.A2DP -> mA2dpRetrySet.add(device);
                    case BluetoothProfile.HEADSET -> mHeadsetRetrySet.add(device);
                    default -> {}
                }
            }
            handleAllProfilesDisconnected(device);
        }
    }

    /**
     * Updates the last connection date in the connection order database for the newly active
     * device.
     *
     * <p>If {@code Flags.admLeActiveDeviceChangeForbidConnectionPolicies()} is false, this is a
     * dual mode audio device (supports classic and LE Audio), and LE Audio is made active:
     *
     * <ul>
     *   <li>If {@link Util#isDualModeAudioEnabled()} is false, A2DP and HFP will be disconnected
     *   <li>ASHA will be disconnected
     * </ul>
     *
     * @param device is the device we just made the active device
     */
    private void processActiveDeviceChanged(BluetoothDevice device, int profile) {
        String log = "processActiveDeviceChanged(" + device + ", " + getProfileName(profile) + ") ";
        if (device == null) {
            Log.d(TAG, log + "Nothing to do");
            return;
        }

        mStorage.onDeviceConnected(device, profile);

        if (Flags.admLeActiveDeviceChangeForbidConnectionPolicies()) {
            Log.d(TAG, log);
            return;
        }

        boolean isDualMode = isDualModeAudioEnabled();
        Log.d(TAG, log + "isDualMode=" + isDualMode);

        if (profile == BluetoothProfile.LE_AUDIO) {
            final var a2dp = mAdapterService.getProfileManager().getA2dp();
            final var headset = mAdapterService.getProfileManager().getHeadset();
            final var leAudio = mAdapterService.getProfileManager().getLeAudio();
            final var hearingAid = mAdapterService.getProfileManager().getHearingAid();

            if (leAudio.isEmpty()) {
                Log.d(TAG, log + "LeAudioService is null");
                return;
            }
            final List<BluetoothDevice> leAudioActiveGroupDevices =
                    leAudio.get().getGroupDevices(leAudio.get().getGroupId(device));

            // Disable classic audio profiles and ASHA for all group devices as lead can change
            for (BluetoothDevice activeGroupDevice : leAudioActiveGroupDevices) {
                if (headset.isPresent() && !isDualMode) {
                    Log.d(TAG, log + "Disable HFP for the LE_AUDIO group: " + activeGroupDevice);
                    headset.get()
                            .setConnectionPolicy(activeGroupDevice, CONNECTION_POLICY_FORBIDDEN);
                }
                if (a2dp.isPresent() && !isDualMode) {
                    Log.d(TAG, log + "Disable A2DP for the LE_AUDIO group: " + activeGroupDevice);
                    a2dp.get().setConnectionPolicy(activeGroupDevice, CONNECTION_POLICY_FORBIDDEN);
                }
                if (hearingAid.isPresent()) {
                    Log.d(TAG, log + "Disable ASHA for the LE_AUDIO group: " + activeGroupDevice);
                    hearingAid
                            .get()
                            .setConnectionPolicy(activeGroupDevice, CONNECTION_POLICY_FORBIDDEN);
                }
            }
        }
    }

    private boolean handleAllProfilesDisconnected(BluetoothDevice device) {
        boolean atLeastOneProfileConnectedForDevice = false;
        boolean allProfilesEmpty = true;
        final var a2dp = mAdapterService.getProfileManager().getA2dp();
        final var headset = mAdapterService.getProfileManager().getHeadset();
        final var leAudio = mAdapterService.getProfileManager().getLeAudio();
        final var pan = mAdapterService.getProfileManager().getPan();
        final var csipSetCoordinator = mAdapterService.getProfileManager().getCsipSetCoordinator();

        if (headset.isPresent()) {
            List<BluetoothDevice> hsConnDevList = headset.get().getConnectedDevices();
            allProfilesEmpty &= hsConnDevList.isEmpty();
            atLeastOneProfileConnectedForDevice |= hsConnDevList.contains(device);
        }
        if (a2dp.isPresent()) {
            List<BluetoothDevice> a2dpConnDevList = a2dp.get().getConnectedDevices();
            allProfilesEmpty &= a2dpConnDevList.isEmpty();
            atLeastOneProfileConnectedForDevice |= a2dpConnDevList.contains(device);
        }
        if (csipSetCoordinator.isPresent()) {
            List<BluetoothDevice> csipConnDevList = csipSetCoordinator.get().getConnectedDevices();
            allProfilesEmpty &= csipConnDevList.isEmpty();
            atLeastOneProfileConnectedForDevice |= csipConnDevList.contains(device);
        }
        if (pan.isPresent()) {
            List<BluetoothDevice> panConnDevList = pan.get().getConnectedDevices();
            allProfilesEmpty &= panConnDevList.isEmpty();
            atLeastOneProfileConnectedForDevice |= panConnDevList.contains(device);
        }
        if (leAudio.isPresent()) {
            List<BluetoothDevice> leAudioConnDevList = leAudio.get().getConnectedDevices();
            allProfilesEmpty &= leAudioConnDevList.isEmpty();
            atLeastOneProfileConnectedForDevice |= leAudioConnDevList.contains(device);
        }

        if (!atLeastOneProfileConnectedForDevice) {
            // Consider this device as fully disconnected, don't bother connecting others
            Log.d(TAG, "handleAllProfilesDisconnected: all profiles disconnected for " + device);
            mHeadsetRetrySet.remove(device);
            mA2dpRetrySet.remove(device);
            // Device fully disconnected: reset HFP flap tracking so a fresh user-initiated
            // reconnect starts clean.
            mHeadsetFlapCount.remove(device);
            if (allProfilesEmpty) {
                Log.d(TAG, "handleAllProfilesDisconnected: no more devices connected");
                // reset retry status so that in the next round we can start retrying connections
                resetStates();
            }
            return true;
        }
        return false;
    }

    private void resetStates() {
        mHeadsetRetrySet.clear();
        mA2dpRetrySet.clear();
        mHeadsetFlapCount.clear();
    }

    @VisibleForTesting
    void autoConnect() {
        String log = "autoConnect(): ";
        Log.d(TAG, log + "delay auto connect by 500 ms");
        if ((mHandler.hasMessages(MESSAGE_AUTO_CONNECT_PROFILES) == false) &&
            (mAdapterService.isQuietModeEnabled()== false)) {
             Log.d(TAG, log + "posting delayed message to handler for auto connect");
             mHandler.postDelayed(() -> autoConnectProfilesDelayed(),
                        AUTO_CONNECT_PROFILES_TIMEOUT_DELAYED.toMillis());
        }
    }

    public void delayA2dpConnect() {
        /*delaying the A2DP connection so that HFP connection can be established first*/
        Log.w(TAG, "delaying the A2dp Connection by " + DELAY_A2DP_SLEEP_MILLIS + "msec");
        try {
            Thread.sleep(DELAY_A2DP_SLEEP_MILLIS);
        } catch(InterruptedException ex) {
            Log.e(TAG, "delayA2dpConnect() was interrupted");
            Thread.currentThread().interrupt();
        }
    }

    void autoConnectProfilesDelayed() {
        String log = "autoConnectProfilesDelayed(): ";
        if (mAdapterService.getState() != State.ON) {
            Log.e(TAG, log + "Bluetooth is not ON. Exiting autoConnect");
            return;
        }
        if (mAdapterService.isQuietModeEnabled()) {
            Log.i(TAG, log + "Bluetooth is in quiet mode. Cancelling autoConnect");
            return;
        }

        final List<BluetoothDevice> mostRecentlyConnectedLeAudioDevices =
                mStorage.getMostRecentlyActiveLeAudioDevices();
        if (Flags.leaudioChangeAutoconnectPolicy()) {
            for (BluetoothDevice leAudioDevice : mostRecentlyConnectedLeAudioDevices) {
                if (Flags.skipAutoConnectForIopDevices()) {
                    if (mAdapterService.interopMatchDevice(
                            InteropUtil.InteropFeature.INTEROP_DISABLE_AUTO_CONNECT,
                            leAudioDevice)) {
                        Log.i(
                                TAG,
                                log
                                        + "Device matched INTEROP_DISABLE_AUTO_CONNECT. "
                                        + "Skipping LE_AUDIO auto-connect: "
                                        + leAudioDevice);
                        continue;
                    }
                }
                Log.d(TAG, log + "Most recent LE_AUDIO device " + leAudioDevice);
                autoConnectLeAudio(leAudioDevice);
            }
        }

        BluetoothDevice mostRecentlyActiveA2dpDevice = mStorage.getMostRecentlyActiveA2dpDevice();
        final List<BluetoothDevice> mostRecentlyConnectedHfpDevices =
                mStorage.getMostRecentlyActiveHfpDevices();
        if (mostRecentlyActiveA2dpDevice != null) {
            // IOP Fix: b/489452506. This is primarily for some specific devices that do not allow
            // the phone side to proactively initiate a connection. Therefore, the auto-reconnection
            // behavior is disabled for this type of devices. (e.g. Tesla Vehicles)
            if (Flags.skipAutoConnectForIopDevices()) {
                if (mAdapterService.interopMatchDevice(
                        InteropUtil.InteropFeature.INTEROP_DISABLE_AUTO_CONNECT,
                        mostRecentlyActiveA2dpDevice)) {
                    Log.i(
                            TAG,
                            log
                                    + "Device matched INTEROP_DISABLE_AUTO_CONNECT. "
                                    + "Skipping auto-connect to avoid race condition: "
                                    + mostRecentlyActiveA2dpDevice);
                    return; // Skip auto-reconnection for the current device
                }
            }

            Log.d(TAG, log + "Most recent A2DP device " + mostRecentlyActiveA2dpDevice);
            autoConnectHeadset(mostRecentlyActiveA2dpDevice);
            //Add a delay to ensure that the HFP connection is
            //established first during auto reconnection.
            delayA2dpConnect();
            autoConnectA2dp(mostRecentlyActiveA2dpDevice);
            autoConnectHidHost(mostRecentlyActiveA2dpDevice);
        } else if (!mostRecentlyConnectedHfpDevices.isEmpty()) {
            for (BluetoothDevice hfpDevice : mostRecentlyConnectedHfpDevices) {
                // IOP Fix: b/489452506. This is primarily for some specific devices that do not
                // allow the phone side to proactively initiate a connection. Therefore, the
                // auto-reconnection behavior is disabled for this type of devices. (e.g. Tesla
                // Vehicles)
                if (Flags.skipAutoConnectForIopDevices()) {
                    if (mAdapterService.interopMatchDevice(
                            InteropUtil.InteropFeature.INTEROP_DISABLE_AUTO_CONNECT, hfpDevice)) {
                        Log.i(
                                TAG,
                                log
                                        + "Device matched INTEROP_DISABLE_AUTO_CONNECT. "
                                        + "Skipping HFP auto-connect: "
                                        + hfpDevice);
                        continue; // Skip auto-reconnection for the current device
                    }
                }

                Log.d(TAG, log + "Most recent HFP device " + hfpDevice);
                autoConnectHeadset(hfpDevice);
            }
        } else {
            if (!Flags.leaudioChangeAutoconnectPolicy()) {
                Log.d(TAG, log + "There was no A2DP/HFP device to auto connect to");
                return;
            }
            if (mostRecentlyConnectedLeAudioDevices.isEmpty()) {
                Log.d(TAG, log + "There was no A2DP/HFP/LE_AUDIO device to auto connect to");
            }
        }
    }

    private void autoConnectA2dp(BluetoothDevice device) {
        String log = "autoConnectA2dp(" + device + "): ";
        final var a2dp = mAdapterService.getProfileManager().getA2dp();
        if (a2dp.isEmpty()) {
            Log.w(TAG, log + "Failed to connect, A2DP service is null");
            return;
        }
        final int connectionPolicy = a2dp.get().getConnectionPolicy(device);
        if (connectionPolicy != CONNECTION_POLICY_ALLOWED) {
            Log.d(TAG, log + "Skipped A2DP auto-connect. connectionPolicy=" + connectionPolicy);
            return;
        }
        Log.d(TAG, log + "Connecting A2DP");
        a2dp.get().connect(device);
    }

    private void autoConnectHeadset(BluetoothDevice device) {
        String log = "autoConnectHeadset(" + device + "): ";
        final var headset = mAdapterService.getProfileManager().getHeadset();
        if (headset.isEmpty()) {
            Log.w(TAG, log + "Failed to connect, HFP service is null");
            return;
        }
        final int connectionPolicy = headset.get().getConnectionPolicy(device);
        if (connectionPolicy != CONNECTION_POLICY_ALLOWED) {
            Log.d(TAG, log + "Skipped HFP auto-connect. connectionPolicy=" + connectionPolicy);
            return;
        }
        Log.d(TAG, log + "Connecting HFP");
        headset.get().connect(device);
    }

    private void autoConnectLeAudio(BluetoothDevice device) {
        String log = "autoConnectLeAudio(" + device + "): ";
        final var leAudio = mAdapterService.getProfileManager().getLeAudio();
        if (leAudio.isEmpty()) {
            Log.w(TAG, log + "Failed to connect, LE_AUDIO service is null");
            return;
        }
        final int connectionPolicy = leAudio.get().getConnectionPolicy(device);
        if (connectionPolicy != CONNECTION_POLICY_ALLOWED) {
            Log.d(TAG, log + "Skipped LE_AUDIO auto-connect. connectionPolicy=" + connectionPolicy);
            return;
        }
        Log.d(TAG, log + "Connecting LE_AUDIO");
        leAudio.get().connect(device);
    }

    private void autoConnectHidHost(BluetoothDevice device) {
        String log = "autoConnectHidHost(" + device + "): ";
        final var hidHost = mAdapterService.getProfileManager().getHidHost();
        if (hidHost.isEmpty()) {
            Log.w(TAG, log + "Failed to connect, HID service is null");
            return;
        }
        final int connectionPolicy = hidHost.get().getConnectionPolicy(device);
        if (connectionPolicy != CONNECTION_POLICY_ALLOWED) {
            Log.d(TAG, log + "Skipped HID auto-connect. connectionPolicy=" + connectionPolicy);
            return;
        }
        Log.d(TAG, log + "Connecting HID");
        hidHost.get().connect(device);
    }

    private void connectOtherProfile(BluetoothDevice device) {
        String log = "connectOtherProfile(" + device + "): ";
        if (!Flags.limitQuietModeToAutoconnect() && mAdapterService.isQuietModeEnabled()) {
            Log.d(TAG, log + "Skip connect to other profile because quiet mode is enabled");
            return;
        }
        if (mConnectOtherProfilesDeviceSet.contains(device)) {
            Log.d(TAG, log + "Callback is already scheduled");
            return;
        }
        mConnectOtherProfilesDeviceSet.add(device);
        Duration delay = CONNECT_OTHER_PROFILES_TIMEOUT;
        if (interopMatch(
                InteropUtil.InteropFeature
                        .INTEROP_PHONE_POLICY_INCREASED_DELAY_CONNECT_OTHER_PROFILES,
                device)) {
            delay = CONNECT_OTHER_PROFILES_TIMEOUT_DELAYED;
        } else if (interopMatch(
                InteropUtil.InteropFeature
                        .INTEROP_PHONE_POLICY_REDUCED_DELAY_CONNECT_OTHER_PROFILES,
                device)) {
            delay = CONNECT_OTHER_PROFILES_REDUCED_TIMEOUT_DELAYED;
        }
        Log.d(TAG, log + "delay=" + delay);
        mHandler.postDelayed(
                () -> {
                    processConnectOtherProfiles(device);
                    mConnectOtherProfilesDeviceSet.remove(device);
                },
                delay.toMillis());
    }

    // This function is called whenever a profile is connected.  This allows any other bluetooth
    // profiles which are not already connected or in the process of connecting to attempt to
    // connect to the device that initiated the connection.  In the event that this function is
    // invoked and there are no current bluetooth connections no new profiles will be connected.
    private void processConnectOtherProfiles(BluetoothDevice device) {
        String log = "processConnectOtherProfiles(" + device + "): ";
        int currentState = mAdapterService.getState();
        if (currentState != State.ON) {
            Log.w(TAG, log + "Bluetooth is " + BluetoothAdapter.nameForState(currentState));
            return;
        }

        /* Make sure that device is still connected before connecting other profiles */
        if (mAdapterService.getConnectionState(device)
                == BluetoothDevice.CONNECTION_STATE_DISCONNECTED) {
            Log.d(TAG, log + "Device is no longer connected");
            return;
        }

        if (handleAllProfilesDisconnected(device)) {
            Log.d(TAG, log + "All profiles are disconnected");
            return;
        }

        final var a2dp = mAdapterService.getProfileManager().getA2dp();
        final var bassClient = mAdapterService.getProfileManager().getBassClient();
        final var battery = mAdapterService.getProfileManager().getBattery();
        final var csipSetCoordinator = mAdapterService.getProfileManager().getCsipSetCoordinator();
        final var hapClient = mAdapterService.getProfileManager().getHapClient();
        final var headset = mAdapterService.getProfileManager().getHeadset();
        final var hidHost = mAdapterService.getProfileManager().getHidHost();
        final var leAudio = mAdapterService.getProfileManager().getLeAudio();
        final var pan = mAdapterService.getProfileManager().getPan();
        final var volumeControl = mAdapterService.getProfileManager().getVolumeControl();

        if (headset.isPresent()) {
            if (!mHeadsetRetrySet.contains(device)
                    && (mHeadsetFlapCount.getOrDefault(device, 0) < MAX_HFP_CONN_RETRY_COUNT)
                    && (headset.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (headset.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying HFP connection");
                mHeadsetRetrySet.add(device);
                headset.get().connect(device);
            }
        }
        if (a2dp.isPresent()) {
            if (!mA2dpRetrySet.contains(device)
                    && (a2dp.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (a2dp.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying A2DP connection");
                mA2dpRetrySet.add(device);
                a2dp.get().connect(device);
            }
        }
        if (pan.isPresent()) {
            List<BluetoothDevice> panConnDevList = pan.get().getConnectedDevices();
            // TODO: the panConnDevList.isEmpty() check below should be removed once
            // Multi-PAN is supported.
            if (panConnDevList.isEmpty()
                    && (pan.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (pan.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying PAN connection");
                pan.get().connect(device);
            }
        }
        if (leAudio.isPresent()) {
            List<BluetoothDevice> leAudioConnDevList = leAudio.get().getConnectedDevices();
            if (!leAudioConnDevList.contains(device)
                    && (leAudio.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (leAudio.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying LE_AUDIO connection");
                leAudio.get().connect(device);
            }
        }
        if (csipSetCoordinator.isPresent()) {
            List<BluetoothDevice> csipConnDevList = csipSetCoordinator.get().getConnectedDevices();
            if (!csipConnDevList.contains(device)
                    && (csipSetCoordinator.get().getConnectionPolicy(device)
                            == CONNECTION_POLICY_ALLOWED)
                    && (csipSetCoordinator.get().getConnectionState(device)
                            == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying CSIP connection");
                csipSetCoordinator.get().connect(device);
            }
        }
        if (volumeControl.isPresent()) {
            List<BluetoothDevice> vcConnDevList = volumeControl.get().getConnectedDevices();
            if (!vcConnDevList.contains(device)
                    && (volumeControl.get().getConnectionPolicy(device)
                            == CONNECTION_POLICY_ALLOWED)
                    && (volumeControl.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying VCP connection");
                volumeControl.get().connect(device);
            }
        }
        if (battery.isPresent()) {
            List<BluetoothDevice> connectedDevices = battery.get().getConnectedDevices();
            if (!connectedDevices.contains(device)
                    && (battery.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (battery.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying BATTERY connection");
                battery.get().connect(device);
            }
        }
        if (hidHost.isPresent()) {
            if ((hidHost.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (hidHost.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying HID connection");
                hidHost.get().connect(device);
            }
        }
        if (bassClient.isPresent()) {
            List<BluetoothDevice> connectedDevices = bassClient.get().getConnectedDevices();
            if (!connectedDevices.contains(device)
                    && (bassClient.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (bassClient.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying BASS connection");
                bassClient.get().connect(device);
            }
        }
        if (Flags.hapOnMainLooper()) {
            hapClient.ifPresent(
                    hap -> {
                        List<BluetoothDevice> connectedDevices = hap.getConnectedDevices();
                        if (!connectedDevices.contains(device)
                                && (hap.getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                                && (hap.getConnectionState(device) == STATE_DISCONNECTED)) {
                            Log.d(TAG, log + "Retrying HAP connection");
                            hap.connect(device);
                        }
                    });
        }
        if (!Flags.hapOnMainLooper() && hapClient.isPresent()) {
            List<BluetoothDevice> connectedDevices = hapClient.get().getConnectedDevices();
            if (!connectedDevices.contains(device)
                    && (hapClient.get().getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    && (hapClient.get().getConnectionState(device) == STATE_DISCONNECTED)) {
                Log.d(TAG, log + "Retrying HAP connection");
                hapClient.get().connect(device);
            }
        }
    }

    /**
     * Automatically initiates connections for all profiles whose connection policy is {@link
     * BluetoothProfile#CONNECTION_POLICY_ALLOWED} on the specified device.
     *
     * <p>This is invoked after service discovery has completed and initial profile connection
     * policies have been set.
     *
     * <p>Profiles are connected sequentially in priority order (e.g. CSIP before LE Audio, Volume
     * Control before LE Audio). Connection attempts are skipped if auto-connecting profiles is
     * disabled via the {@code bluetooth.auto_connect_profiles.enabled} system property.
     *
     * @param device the remote {@link BluetoothDevice} whose allowed profiles should be connected
     */
    void autoConnectAllowedProfiles(BluetoothDevice device) {
        String log = "autoConnectAllowedProfiles(" + device + "): ";
        if (mAdapterService.getState() != State.ON) {
            Log.w(TAG, log + "Adapter is not ON, won't auto connect allowed profiles");
            return;
        }

        if (!mAutoConnectProfilesEnabled) {
            Log.d(
                    TAG,
                    log + "Auto connecting allowed profiles after service discovery is disabled");
            return;
        }

        int bondState = mAdapterService.getBondState(device);
        if (bondState == BluetoothDevice.BOND_NONE) {
            Log.d(TAG, log + "Device in BOND_NONE state, won't auto connect allowed profiles");
            return;
        }

        Log.d(
                TAG,
                log
                        + "Auto connecting allowed profiles. bondState="
                        + bondStateToString(bondState));

        final var profileManager = mAdapterService.getProfileManager();
        final List<Optional<? extends ConnectableProfile>> profiles =
                List.of(
                        profileManager.getHidHost(),
                        profileManager.getHeadset(),
                        profileManager.getA2dp(),
                        profileManager.getCsipSetCoordinator(),
                        profileManager.getVolumeControl(),
                        profileManager.getPan(),
                        profileManager.getLeAudio(),
                        profileManager.getHearingAid(),
                        profileManager.getHapClient(),
                        profileManager.getBassClient(),
                        profileManager.getBattery(),
                        profileManager.getMcpClient(),
                        profileManager.getCcpClient());

        for (Optional<? extends ConnectableProfile> profile : profiles) {
            profile.filter(p -> p.getConnectionPolicy(device) == CONNECTION_POLICY_ALLOWED)
                    .ifPresent(
                            p -> {
                                Log.v(TAG, log + "Connecting " + getProfileName(p.getProfileId()));
                                if (p instanceof HapClientService hap && Flags.hapOnMainLooper()) {
                                    hap.syncPost(h -> h.connect(device));
                                } else {
                                    p.connect(device);
                                }
                            });
        }
    }
}
