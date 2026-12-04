//
// Created by leoll2 on 11/13/20.
// Copyright (c) 2020 Leonardo Lai. All rights reserved.
//

#ifndef UDPDK_SYNC_H
#define UDPDK_SYNC_H

#define UDPDK_IPC_APP2POLL "IPC_channel_app_to_pol"
#define UDPDK_IPC_POLL2APP "IPC_channel_pol_to_app"
#define UDPDK_IPC_MSGPOOL "IPC_msg_pool"

int udpdk_init_ipc_channel(void);

int udpdk_retrieve_ipc_channel(void);

int udpdk_ipc_wait_for_app(void);

int udpdk_ipc_wait_for_poller(void);

void udpdk_ipc_notify_to_app(void);

void udpdk_ipc_notify_to_poller(void);

#endif // UDPDK_SYNC_H
