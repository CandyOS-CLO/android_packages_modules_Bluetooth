/*
 * Copyright (C) 2022 The Android Open Source Project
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

#pragma once

#include <functional>
#include <memory>
#include <string>

#include "common/contextual_callback.h"
#include "hci/address.h"
#include "hci/hci_packets.h"
#include "os/handler.h"

namespace bluetooth {
namespace hci {
namespace acl_manager {

// The AclScheduler is responsible for *scheduling* ACL connection-related operations (outgoing
// connections, incoming connections, and remote name requests). It maintains a queue of operations
// initiated by us, and tracks all incoming connections. We should never initiate a connection
// operation directly - instead, it should always pass through this class, so that we can be sure
// that it does not conflict with other operations.
//
// However, it does not perform any actual HCI operations itself - it simply takes in callbacks, and
// executes them at the appropriate time.
class AclScheduler {
public:
  // TODO: there shouldbe SchedulerInterface that doesn't have constrcutor/destructor
  AclScheduler(os::Handler* handler);
  virtual ~AclScheduler();

  // Schedule an ACL Create Connection request
  void EnqueueOutgoingAclConnection(Address address,
                                    common::ContextualOnceCallback<void()> start_connection);

  // Inform the scheduler that we are handling an incoming connection. This will block all future
  // outgoing ACL connection events until the incoming connection is deregistered.
  void RegisterPendingIncomingConnection(Address address);

  // Report that an ACL connection has completed, and dispatch to the appropriate callback based on
  // the internal state. Then, start the next operation. The status of the Connection Complete
  // decides how a deferred incoming accept for the same address is resolved (see
  // HandleIncomingConnectionRequest).
  virtual void ReportAclConnectionCompletion(
          const ConnectionCompleteView& connection_complete,
          common::ContextualOnceCallback<void()> handle_outgoing_connection,
          common::ContextualOnceCallback<void()> handle_incoming_connection,
          common::ContextualOnceCallback<void(const std::string&)> handle_unknown_connection);

  // Same as above, but for the outgoing ACL connection in particular (and no callbacks)
  void ReportOutgoingAclConnectionFailure();

  // Cancel an ACL connection. If the request is already outgoing, we will invoke cancel_connection,
  // without clearing the outgoing request. Otherwise, we will remove the request from the queue,
  // invoke cancel_connection_completed, and execute the next request in the queue.
  void CancelAclConnection(Address address,
                           common::ContextualOnceCallback<void()> cancel_connection,
                           common::ContextualOnceCallback<void()> cancel_connection_completed);

  // Decide when to accept an incoming connection request from `address`, which the caller has
  // already registered with RegisterPendingIncomingConnection.
  //  - No outgoing Create Connection to this address is in flight: any queued (not yet sent) one is
  //    dropped and `accept` runs right away.
  //  - A Create Connection to this address is already at the controller (page/accept collision):
  //    `accept` is held back until that outgoing connection completes. If it fails (the controller
  //    resolves the collision itself, typically with Controller Busy), `accept` runs then and the
  //    pending incoming is kept for its own Connection Complete. If it succeeds, `reject` runs and
  //    the pending incoming is dropped. If it is still unresolved after a short grace period,
  //    `cancel_outgoing` (Create Connection Cancel) and `accept` run. `accept` also runs, without
  //    the grace period, when the outgoing is cancelled through CancelAclConnection or never
  //    starts (ReportOutgoingAclConnectionFailure).
  void HandleIncomingConnectionRequest(Address address,
                                       common::ContextualOnceCallback<void()> accept,
                                       common::ContextualOnceCallback<void()> reject,
                                       common::ContextualOnceCallback<void()> cancel_outgoing);

  // The Accept Connection Request for `address` failed, so no Connection Complete will follow for
  // it. Drop the pending incoming registration without touching any outgoing connection.
  void ReportIncomingAcceptFailure(Address address);

  // Schedule a Remote Name Request. When the request is started, start_request will be invoked. If
  // the request is cancelled before it is dequeued, cancel_request_completed will be invoked.
  void EnqueueRemoteNameRequest(Address address,
                                common::ContextualOnceCallback<void()> start_request,
                                common::ContextualOnceCallback<void()> cancel_request_completed);

  // Report that a Remote Name Request connection has completed, so we can resume popping from the
  // queue.
  void ReportRemoteNameRequestCompletion(Address address);

  // Cancel an Remote Name Request. If the request is already outgoing, we will invoke
  // cancel_request, without clearing the outgoing request. Otherwise, we will invoke the
  // cancel_request_completed callback registered on the initial enqueue.
  void CancelRemoteNameRequest(Address address,
                               common::ContextualOnceCallback<void()> cancel_request);

  // Register a predicate the scheduler can use to check whether an address already has an
  // established ACL connection. An RNR to such an address does not need the controller's paging
  // resource, so it is dispatched immediately instead of being serialized behind unrelated
  // outgoing operations. If never set (or it returns false), behavior is unchanged.
  void SetConnectionCheckCallback(std::function<bool(Address)> is_already_connected);

private:
  struct impl;
  std::unique_ptr<impl> pimpl_;
};

}  // namespace acl_manager
}  // namespace hci
}  // namespace bluetooth
