//
// Created by leoll2 on 11/13/20.
// Copyright (c) 2020 Leonardo Lai. All rights reserved.
//

#include <unistd.h>

#include <rte_common.h>
#include <rte_errno.h>
#include <rte_lcore.h>
#include <rte_log.h>
#include <rte_mempool.h>

#include "udpdk_sync.h"

#define RTE_LOGTYPE_IPCINIT RTE_LOGTYPE_USER1
#define RTE_LOGTYPE_IPCNOTIFY RTE_LOGTYPE_USER1

#define UDPDK_WAIT_TIME_US 50000
#define UDPDK_WAIT_MAX_CYCLES 200
extern struct rte_ring    *ipc_app_to_pol;
extern struct rte_ring    *ipc_pol_to_app;
extern struct rte_mempool *ipc_msg_pool;

/* Initialize IPC channel for the synchonization between app and poller processes */
int udpdk_init_ipc_channel(void)
{
    /* if the ring count is set 1, may cause the APP->Poller notification to fail */
    ipc_app_to_pol = rte_ring_create(UDPDK_IPC_APP2POLL, 8, rte_socket_id(), RING_F_SP_ENQ | RING_F_SC_DEQ);
    if (ipc_app_to_pol == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to create ring: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    ipc_pol_to_app = rte_ring_create(UDPDK_IPC_POLL2APP, 8, rte_socket_id(), RING_F_SP_ENQ | RING_F_SC_DEQ);
    if (ipc_pol_to_app == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to create ring: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    ipc_msg_pool = rte_mempool_create(UDPDK_IPC_MSGPOOL, 5, 64, 0, 0, NULL, NULL, NULL, NULL, rte_socket_id(), 0);
    if (ipc_msg_pool == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to create message mempool: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    return 0;
}

/* Retrieve IPC channel for the synchonization between app and poller processes */
int udpdk_retrieve_ipc_channel(void)
{
    ipc_app_to_pol = rte_ring_lookup(UDPDK_IPC_APP2POLL);
    if (ipc_app_to_pol == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to search a ring: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    ipc_pol_to_app = rte_ring_lookup(UDPDK_IPC_POLL2APP);
    if (ipc_pol_to_app == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to search a ring: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    ipc_msg_pool = rte_mempool_lookup(UDPDK_IPC_MSGPOOL);
    if (ipc_msg_pool == NULL) {
        RTE_LOG(ERR, IPCINIT, "Failed to search message mempool: %s\n", rte_strerror(rte_errno));
        return -1;
    }

    return 0;
}

/* Wait for a signal from the application to the poller */
int udpdk_ipc_wait_for_app(void)
{
    void *sync_msg;
    int   c = 0;

    while (rte_ring_dequeue(ipc_app_to_pol, &sync_msg) < 0) {
        usleep(UDPDK_WAIT_TIME_US);
        c++;
        if (c > UDPDK_WAIT_MAX_CYCLES) {
            RTE_LOG(ERR, IPCNOTIFY, "App->Poller wait for notification failed\n");
            return -1;
        }
    }

    rte_mempool_put(ipc_msg_pool, sync_msg);

    return 0;
}

/* Wait for a signal from the poller to the application */
int udpdk_ipc_wait_for_poller(void)
{
    void *sync_msg;
    int   c = 0;

    while (rte_ring_dequeue(ipc_pol_to_app, &sync_msg) < 0) {
        usleep(UDPDK_WAIT_TIME_US);
        c++;
        if (c > UDPDK_WAIT_MAX_CYCLES) {
            RTE_LOG(ERR, IPCNOTIFY, "Poller->App wait for notification failed\n");
            return -1;
        }
    }

    rte_mempool_put(ipc_msg_pool, sync_msg);

    RTE_LOG(INFO, IPCNOTIFY, "Poller->App wait for notification successfully\n");

    return 0;
}

/* Send a notification signal from the poller to the application */
void udpdk_ipc_notify_to_app(void)
{
    void *sync_msg;

    if (rte_mempool_get(ipc_msg_pool, &sync_msg) < 0) {
        rte_panic("Failed to get a sync message from the pool\n");
    }
    // NOTE: no need to write anything in the message
    if (rte_ring_enqueue(ipc_pol_to_app, sync_msg) < 0) {
        RTE_LOG(ERR, IPCNOTIFY, "Poller->App notification failed - message discarded\n");
        rte_mempool_put(ipc_msg_pool, sync_msg);
    }
}

/* Send a notification signal from the application to the poller */
void udpdk_ipc_notify_to_poller(void)
{
    void *sync_msg;

    if (rte_mempool_get(ipc_msg_pool, &sync_msg) < 0) {
        rte_panic("Failed to get a sync message from the pool\n");
    }

    // NOTE: no need to write anything in the message
    if (rte_ring_enqueue(ipc_app_to_pol, sync_msg) < 0) {
        RTE_LOG(ERR, IPCNOTIFY, "App->Poller notification failed - message discarded\n");
        rte_mempool_put(ipc_msg_pool, sync_msg);
    }
}
