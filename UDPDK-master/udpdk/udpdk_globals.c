//
// Created by leoll2 on 9/28/20.
// Copyright (c) 2020 Leonardo Lai. All rights reserved.
//

#include "udpdk_constants.h"
#include "udpdk_types.h"

volatile int interrupted = 0;

udpdk_config_t config;

int primary_argc = 0;

int secondary_argc = 0;

char *primary_argv[UDPDK_MAX_ARGC];

char *secondary_argv[UDPDK_MAX_ARGC];

struct rte_mempool *rx_pktmbuf_pool = NULL; // need by rte_eth_rx_queue_setup

struct rte_mempool *tx_pktmbuf_pool = NULL; // need by sendto API to get a mbuf for pkt

struct rte_mempool *tx_pktmbuf_direct_pool = NULL; // need by IP fragmentation

struct rte_mempool *tx_pktmbuf_indirect_pool = NULL; // need by IP fragmentation

struct udpdk_exch_zone_info *exch_zone_desc = NULL;

struct udpdk_exch_slot *exch_slots = NULL;

struct rte_ring *ipc_app_to_pol = NULL;

struct rte_ring *ipc_pol_to_app = NULL;

struct rte_mempool *ipc_msg_pool = NULL;
