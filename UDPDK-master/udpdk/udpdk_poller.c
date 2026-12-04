//
// Created by leoll2 on 9/27/20.
// Copyright (c) 2020 Leonardo Lai. All rights reserved.
//

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

#include <rte_common.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_ip_frag.h>
#include <rte_lcore.h>
#include <rte_log.h>
#include <rte_mbuf.h>
#include <rte_memory.h>
#include <rte_mempool.h>
#include <rte_memzone.h>
#include <rte_per_lcore.h>
#include <rte_ring.h>
#include <rte_string_fns.h>

#include "udpdk_bind_table.h"
#include "udpdk_constants.h"
#include "udpdk_dump.h"
#include "udpdk_shmalloc.h"
#include "udpdk_sync.h"
#include "udpdk_types.h"

#define RTE_LOGTYPE_POLLBODY RTE_LOGTYPE_USER1
#define RTE_LOGTYPE_POLLINIT RTE_LOGTYPE_USER1
#define RTE_LOGTYPE_POLLINTR RTE_LOGTYPE_USER1

static volatile int poller_alive = 1;

extern struct udpdk_exch_zone_info *exch_zone_desc;
extern struct udpdk_exch_slot      *exch_slots;
extern udpdk_list_t               **sock_bind_table;
extern const struct rte_memzone    *bind_info_alloc;
extern struct rte_ring             *ipc_app_to_pol;
extern struct rte_ring             *ipc_pol_to_app;
extern struct rte_mempool          *ipc_msg_pool;

/* Descriptor of a RX queue */
struct udpdk_rx_queue {
    struct rte_mbuf        *rx_mbuf_table[UDPDK_RX_MBUF_TABLE_SIZE];
    struct rte_ip_frag_tbl *frag_tbl; // table to store incoming packet fragments
    struct rte_mempool     *pool; // pool of mbufs
    uint16_t                portid;
};

struct udpdk_tx_queue {
    struct rte_mbuf    *tx_mbuf_table[UDPDK_TX_MBUF_TABLE_SIZE];
    struct rte_mempool *direct_pool; // IP fragmentation needed, rte_ipv4_fragment_packet
    struct rte_mempool *indirect_pool; // IP fragmentation needed, rte_ipv4_fragment_packet
};

/* Descriptor of each lcore (queue configuration) */
struct udpdk_queue_conf {
    struct udpdk_rx_queue        rx_queue;
    struct udpdk_tx_queue        tx_queue;
    struct rte_ip_frag_death_row death_row;
} __rte_cache_aligned;

static struct udpdk_queue_conf lcore_qconf[RTE_MAX_LCORE];

/* Poller signal handler */
static void udpdk_poller_sighandler(int sig)
{
    RTE_LOG(INFO, POLLINTR, "Received request to stop\n");
    poller_alive = 0;
}

/* Get the name of the rings of exchange slots */
static inline const char *udpdk_get_exch_ring_name(unsigned id, enum exch_ring_func func)
{
    static char buffer[sizeof(UDPDK_EXCH_RX_RING_NAME) + 8];

    if (func == EXCH_RING_RX) {
        snprintf(buffer, sizeof(buffer), UDPDK_EXCH_RX_RING_NAME, id);
    } else {
        snprintf(buffer, sizeof(buffer), UDPDK_EXCH_TX_RING_NAME, id);
    }

    return buffer;
}

/* Initialize the allocators */
static int udpdk_setup_allocators(void)
{
    bind_info_alloc = udpdk_retrieve_allocator("bind_info_alloc");
    if (bind_info_alloc == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve bind_info shmem allocator\n");
        return -1;
    }

    if (udpdk_list_reinit() < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve list shmem allocators\n");
        return -1;
    }

    return 0;
}

/* Initialize the queues for this lcore */
static int udpdk_setup_queues(void)
{
    unsigned                 lcore_id;
    unsigned                 socket_id;
    uint64_t                 frag_cycles;
    struct udpdk_queue_conf *qconf;

    lcore_id = rte_lcore_id();
    socket_id = rte_socket_id();
    qconf = &lcore_qconf[lcore_id];
    frag_cycles = (rte_get_tsc_hz() + MS_PER_S - 1) / MS_PER_S * UDPDK_MAX_FLOW_TTL;

    // Pool of mbufs for RX
    // NOTE actually unused because pool is needed only to initialize a queue, which is done in 'application' anyway
    qconf->rx_queue.pool = rte_mempool_lookup(UDPDK_MBUF_PKTMBUF_POOL_RX_NAME);
    if (qconf->rx_queue.pool == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve pool of mbufs for RX\n");
        return -1;
    }

    // Fragment table
    qconf->rx_queue.frag_tbl = rte_ip_frag_table_create(UDPDK_NUM_FLOWS_DEF, UDPDK_IP_FRAG_TBL_BUCKET_ENTRIES,
        UDPDK_NUM_FLOWS_MAX, frag_cycles, socket_id);
    if (qconf->rx_queue.frag_tbl == NULL) {
        RTE_LOG(ERR, POLLINIT, "ip_frag_tbl_create(%u) on lcore %u failed\n", UDPDK_NUM_FLOWS_DEF, lcore_id);
        return -1;
    }
    RTE_LOG(INFO, POLLINIT, "Created IP fragmentation table\n");

    // Pool of direct mbufs for TX
    qconf->tx_queue.direct_pool = rte_mempool_lookup(UDPDK_PKTMBUF_POOL_DIRECT_TX_NAME);
    if (qconf->tx_queue.direct_pool == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve pool of direct mbufs for TX\n");
        return -1;
    }

    // Pool of indirect mbufs for TX
    qconf->tx_queue.indirect_pool = rte_mempool_lookup(UDPDK_PKTMBUF_POOL_INDIRECT_TX_NAME);
    if (qconf->tx_queue.indirect_pool == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve pool of indirect mbufs for TX\n");
        return -1;
    }

    return 0;
}

/* Setup the data structures needed to exchange packets with the app */
static int udpdk_setup_exch_zone(void)
{
    uint16_t                  i;
    const struct rte_memzone *mz;

    // Retrieve the exchange zone descriptor in shared memory
    mz = rte_memzone_lookup(UDPDK_EXCH_MEMZONE_NAME);
    if (mz == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve exchange memzone descriptor\n");
        return -1;
    }
    exch_zone_desc = mz->addr;

    // Allocate enough memory to store the exchange slots
    exch_slots = rte_zmalloc(UDPDK_EXCH_SLOTS_NAME, sizeof(*exch_slots) * UDPDK_NUM_SOCKETS_MAX, 0);
    if (exch_slots == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot allocate memory for exchange slots\n");
        return -1;
    }

    for (i = 0; i < UDPDK_NUM_SOCKETS_MAX; i++) {
        // Retrieve the RX queue for each slot
        exch_slots[i].rx_q = rte_ring_lookup(udpdk_get_exch_ring_name(i, EXCH_RING_RX));
        if (exch_slots[i].rx_q == NULL) {
            RTE_LOG(ERR, POLLINIT, "Failed to retrieve rx ring queue for exchanger %u\n", i);
            return -1;
        }

        // Retrieve the TX queue for each slot
        exch_slots[i].tx_q = rte_ring_lookup(udpdk_get_exch_ring_name(i, EXCH_RING_TX));
        if (exch_slots[i].tx_q == NULL) {
            RTE_LOG(ERR, POLLINIT, "Failed to retrieve tx ring queue for exchanger %u\n", i);
            return -1;
        }
        // rx_buffer and rx_count are already zeroed thanks to zmalloc
    }

    return 0;
}

/* Retrieve the L4 switching table (initialized by the primary) */
static int udpdk_setup_udp_table(void)
{
    const struct rte_memzone *sock_bind_table_mz;

    sock_bind_table_mz = rte_memzone_lookup(UDPDK_UDP_BIND_TABLE_NAME);
    if (sock_bind_table_mz == NULL) {
        RTE_LOG(ERR, POLLINIT, "Cannot retrieve L4 switching table memory\n");
        return -1;
    }

    sock_bind_table = sock_bind_table_mz->addr;

    return 0;
}

/* Initialize UDPDK packet poller (which runs in a separate process w.r.t. app) */
int udpdk_poller_init(int argc, char *argv[])
{
    int retval;

    // Initialize EAL
    retval = rte_eal_init(argc, argv);
    if (retval < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot initialize EAL for poller\n");
        return -1;
    }

    // Setup signals for termination
    signal(SIGINT, udpdk_poller_sighandler);
    signal(SIGTERM, udpdk_poller_sighandler);

    // Initialize the IPC channel to synchronize with the app
    while (udpdk_retrieve_ipc_channel() < 0) {
        RTE_LOG(INFO, POLLINIT, "Waiting for the DPDK primary process to initialize IPC...\n");
        if (!poller_alive) {
            RTE_LOG(INFO, POLLINIT, "Poller exiting prematurely due to interrupt\n");
            return -1;
        }
        sleep(1);
    }

    RTE_LOG(INFO, POLLINIT, "DPDK primary process IPC initialized\n");

    // Wait for a synchronization signal from the application process before proceeding
    (void)udpdk_ipc_wait_for_app();

    // Setup memory allocators
    retval = udpdk_setup_allocators();
    if (retval < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot setup allocators for poller\n");
        return -1;
    }

    // Setup RX/TX queues
    retval = udpdk_setup_queues();
    if (retval < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot setup queues for poller\n");
        return -1;
    }

    // Setup buffers for exchange slots
    retval = udpdk_setup_exch_zone();
    if (retval < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot setup exchange zone for poller\n");
        return -1;
    }

    // Setup table for UDP port switching
    retval = udpdk_setup_udp_table();
    if (retval < 0) {
        RTE_LOG(ERR, POLLINIT, "Cannot setup table for UDP port switching\n");
        return -1;
    }

    // Notify the primary about the successful initialization
    udpdk_ipc_notify_to_app();

    return 0;
}

static void udpdk_flush_rx_queue(uint16_t idx)
{
    uint16_t         j;
    struct rte_ring *rx_q;

    // Skip if no packets received
    if (exch_slots[idx].rx_count == 0)
        return;

    // Get a reference to the appropriate ring in shared memory (lookup by name)
    rx_q = exch_slots[idx].rx_q;

    // Put the packets in the ring
    if (rte_ring_enqueue_bulk(rx_q, (void **)exch_slots[idx].rx_buffer, exch_slots[idx].rx_count, NULL) == 0) {
        for (j = 0; j < exch_slots[idx].rx_count; j++)
            rte_pktmbuf_free(exch_slots[idx].rx_buffer[j]);
    }
    exch_slots[idx].rx_count = 0;
}

static inline void udpdk_enqueue_rx_packet(uint8_t exch_buf_idx, struct rte_mbuf *buf)
{
    // Enqueue the packet for the appropriate exch buffer, and increment the counter
    exch_slots[exch_buf_idx].rx_buffer[exch_slots[exch_buf_idx].rx_count++] = buf;
}

static inline uint16_t udpdk_is_udp_pkt(struct rte_ipv4_hdr *ip_hdr)
{
    return (ip_hdr->next_proto_id == IPPROTO_UDP);
}

static inline uint16_t udpdk_get_udp_dst_port(struct rte_udp_hdr *udp_hdr)
{
    return udp_hdr->dst_port;
}

static inline unsigned long udpdk_get_ipv4_dst_addr(struct rte_ipv4_hdr *ip_hdr)
{
    return ip_hdr->dst_addr;
}

// TODO udpdk_reassemble() is given too much responsibility: decompose into multiple functions
static inline void udpdk_reassemble(struct rte_mbuf *m, uint16_t portid, uint32_t queue,
    struct udpdk_queue_conf *qconf, uint64_t tms)
{
    struct rte_ether_hdr         *eth_hdr;
    struct rte_ipv4_hdr          *ip_hdr;
    struct rte_ip_frag_tbl       *tbl;
    struct rte_ip_frag_death_row *dr;
    struct udpdk_rx_queue        *rxq;
    struct udpdk_bind_info       *bi;
    uint16_t                      udp_dst_port;
    unsigned long                 ip_dst_addr;
    int                           sock_id;
    bool                          delivered_once = false;
    bool                          delivered_last = false;

    rxq = &qconf->rx_queue;

    eth_hdr = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);

    /* if packet is IPv4 */
    if (RTE_ETH_IS_IPV4_HDR(m->packet_type)) {
        ip_hdr = (struct rte_ipv4_hdr *)(eth_hdr + 1);

        /* if it is a fragmented packet, then try to reassemble. */
        if (rte_ipv4_frag_pkt_is_fragmented(ip_hdr)) {
            struct rte_mbuf *mo;

            tbl = rxq->frag_tbl;
            dr = &qconf->death_row;

            // prepare mbuf (setup l2_len/l3_len)
            m->l2_len = sizeof(*eth_hdr);
            m->l3_len = sizeof(*ip_hdr);

            // Handle this fragment (returns # of fragments if all already received, NULL otherwise)
            mo = rte_ipv4_frag_reassemble_packet(tbl, dr, m, tms, ip_hdr);
            if (mo == NULL) {
                // More fragments needed to be collected...
                return;
            }

            // Reassembled packet (update pointers to headers if needed)
            if (mo != m) {
                m = mo;
                eth_hdr = rte_pktmbuf_mtod(m, struct rte_ether_hdr *);
                ip_hdr = (struct rte_ipv4_hdr *)(eth_hdr + 1);
                // TODO must fix the IP header checksum as done in ip-sec example
            }
        }
    } else {
        RTE_LOG(WARNING, POLLBODY, "Received non-IPv4 packet, showing content below:\n");
        udpdk_dump_mbuf(m);
        return;
    }

    if (!udpdk_is_udp_pkt(ip_hdr)) {
        RTE_LOG(WARNING, POLLBODY, "Received non-UDP packet (proto_id=%u).\n", ip_hdr->next_proto_id);
        return;
    }

    udp_dst_port = udpdk_get_udp_dst_port((struct rte_udp_hdr *)(ip_hdr + 1));
    ip_dst_addr = udpdk_get_ipv4_dst_addr(ip_hdr);

    // Find the sock_ids corresponding to the UDP dst port (L4 switching) and enqueue the packet to its queue
    udpdk_list_t *binds = udpdk_btable_get_bindings(udp_dst_port);
    if (binds == NULL) {
        RTE_LOG(WARNING, POLLBODY, "Dropping packet for dst port %d: no socket bound\n", ntohs(udp_dst_port));
        return;
    }

    udpdk_list_iterator_t *it = udpdk_list_iterator_new(binds, LIST_HEAD);
    udpdk_list_node_t     *node;
    while ((node = udpdk_list_iterator_next(it))) {
        bi = (struct udpdk_bind_info *)(node->val);
        unsigned long bind_ip_addr = bi->ip_addr.s_addr;
        bool          bind_reuseaddr = bi->reuse_addr;
        bool          bind_reuseport = bi->reuse_port;

        // TODO the semantic should be more complex actually:
        //   if dest address is unicast and SO_REUSEPORT, should load balance
        //   if dest address is broadcast and SO_REUSEADDR or SO_REUSEPORT, should deliver to all
        if (likely((ip_dst_addr == bind_ip_addr) || (bind_ip_addr == INADDR_ANY))) { // If matching
            // Deliver to this socket
            udpdk_enqueue_rx_packet(bi->sockfd, m);
            delivered_once = true;

            // If other socket may exist on the same port, keep scanning
            if (bind_reuseaddr || bind_reuseport) {
                m = rte_pktmbuf_clone(m, rxq->pool);
                delivered_last = false;
                continue;
            } else {
                delivered_last = true;
                break;
            }
        }
    }

    if (!delivered_last) {
        rte_pktmbuf_free(m);
    }

    if (!delivered_once) {
        RTE_LOG(WARNING, POLLBODY, "Dropped packet to dst port %d: no socket matching\n", ntohs(udp_dst_port));
    }

    udpdk_list_iterator_destroy(it);
}

static inline void udpdk_flush_tx_table(struct rte_mbuf **tx_mbuf_table, uint16_t tx_count)
{
    int tx_sent;
    tx_sent = rte_eth_tx_burst(UDPDK_PORT_TX, UDPDK_QUEUE_TX, tx_mbuf_table, tx_count);
    if (unlikely(tx_sent < tx_count)) {
        // Free unsent mbufs
        do {
            rte_pktmbuf_free(tx_mbuf_table[tx_sent]);
        } while (++tx_sent < tx_count);
    }
}

/* Packet polling routine */
void udpdk_poller_body(void)
{
    unsigned                    lcore_id;
    uint64_t                    cur_tsc;
    struct udpdk_queue_conf    *qconf;
    struct rte_mbuf           **rx_mbuf_table;
    struct rte_mbuf           **tx_mbuf_table;
    struct rte_mbuf            *pkt = NULL;
    const struct rte_ether_hdr *old_eth_hdr;
    struct rte_ether_hdr       *new_eth_hdr;
    uint16_t                    rx_count = 0, tx_count = 0;
    uint64_t                    ol_flags;
    int                         n_fragments;
    int                         i, j, k;

    lcore_id = rte_lcore_id();
    qconf = &lcore_qconf[lcore_id];
    rx_mbuf_table = qconf->rx_queue.rx_mbuf_table;
    tx_mbuf_table = qconf->tx_queue.tx_mbuf_table;

    while (poller_alive) {
        // Get current timestamp (needed for reassembly)
        cur_tsc = rte_rdtsc();

        // Transmit packets to DPDK port UDPDK_PORT_TX (queue UDPDK_QUEUE_TX)
        for (i = 0; i < UDPDK_NUM_SOCKETS_MAX; i++) {
            if (!exch_zone_desc->slots[i].used) {
                continue;
            }

            while (tx_count < UDPDK_BURST_SIZE) {
                // Try to dequeue one packet (and move to next slot if this was empty)
                if (rte_ring_dequeue(exch_slots[i].tx_q, (void **)&pkt) < 0) {
                    break;
                }

                // Fragment the packet if needed
                if (likely(pkt->pkt_len <= UDPDK_IPV4_MTU_DEFAULT)) { // fragmentation not needed
                    tx_mbuf_table[tx_count] = pkt;
                    tx_count++;
                } else { // fragmentation needed
                    // Save the Ethernet header and strip it (because fragmentation applies from IPv4 header)
                    old_eth_hdr = rte_pktmbuf_mtod(pkt, const struct rte_ether_hdr *);
                    rte_pktmbuf_adj(pkt, (uint16_t)sizeof(struct rte_ether_hdr));

                    // Put the fragments in the TX table, one after the other starting from the pos of the last mbuf
                    n_fragments = rte_ipv4_fragment_packet(pkt, &tx_mbuf_table[tx_count],
                        (uint16_t)(UDPDK_TX_MBUF_TABLE_SIZE - tx_count), UDPDK_IPV4_MTU_DEFAULT,
                        qconf->tx_queue.direct_pool, qconf->tx_queue.indirect_pool);

                    // Free the original mbuf
                    rte_pktmbuf_free(pkt);

                    // Checksum must be recomputed
                    ol_flags = (PKT_TX_IPV4 | PKT_TX_IP_CKSUM);

                    if (unlikely(n_fragments < 0)) {
                        RTE_LOG(ERR, POLLBODY, "Failed to fragment a packet\n");
                        break;
                    }

                    // Re-attach (and adjust) the Ethernet header to each fragment
                    for (j = tx_count; j < tx_count + n_fragments; j++) {
                        pkt = tx_mbuf_table[j];
                        new_eth_hdr = (struct rte_ether_hdr *)rte_pktmbuf_prepend(pkt, sizeof(struct rte_ether_hdr));
                        if (unlikely(new_eth_hdr == NULL)) {
                            RTE_LOG(ERR, POLLBODY, "mbuf has no room to rebuild the Ethernet header\n");
                            for (k = tx_count; k < tx_count + n_fragments; k++) {
                                rte_pktmbuf_free(tx_mbuf_table[k]);
                            }
                            tx_count -= n_fragments; // Subtract first, then break, then add back.
                            break;
                        }

                        new_eth_hdr->ether_type = old_eth_hdr->ether_type;
                        rte_ether_addr_copy(&old_eth_hdr->s_addr, &new_eth_hdr->s_addr);
                        rte_ether_addr_copy(&old_eth_hdr->d_addr, &new_eth_hdr->d_addr);
                        pkt->packet_type = RTE_PTYPE_L2_ETHER | RTE_PTYPE_L3_IPV4 | RTE_PTYPE_L4_UDP;
                        pkt->ol_flags |= ol_flags;
                        pkt->l2_len = sizeof(struct rte_ether_hdr);
                        pkt->l3_len = sizeof(struct rte_ipv4_hdr);
                    }

                    tx_count += n_fragments;
                }
            }

            // If a batch of packets is ready, send it
            if (tx_count >= UDPDK_BURST_SIZE) {
                udpdk_flush_tx_table(tx_mbuf_table, tx_count);
                tx_count = 0;
            }
        }

        // Flush remaining packets (otherwise we'd need a timeout to ensure progress for sporadic traffic)
        if (tx_count > 0) {
            udpdk_flush_tx_table(tx_mbuf_table, tx_count);
            tx_count = 0;
        }

        // Receive packets from DPDK port UDPDK_PORT_RX (queue UDPDK_QUEUE_RX)   TODO use more queues (RSS)
        rx_count = rte_eth_rx_burst(UDPDK_PORT_RX, UDPDK_QUEUE_RX, rx_mbuf_table, UDPDK_RX_MBUF_TABLE_SIZE);

        if (likely(rx_count > 0)) {
            // Prefetch some packets (to reduce cache misses later) (第一轮预取)
            for (j = 0; j < UDPDK_PREFETCH_OFFSET && j < rx_count; j++) {
                rte_prefetch0(rte_pktmbuf_mtod(rx_mbuf_table[j], void *));
            }

            // Prefetch the remaining packets, and reassemble the first ones (第二轮预取 + 第一批重组)
            for (j = 0; j < (rx_count - UDPDK_PREFETCH_OFFSET); j++) {
                rte_prefetch0(rte_pktmbuf_mtod(rx_mbuf_table[j + UDPDK_PREFETCH_OFFSET], void *));
                udpdk_reassemble(rx_mbuf_table[j], UDPDK_PORT_RX, UDPDK_QUEUE_RX, qconf, cur_tsc);
            }

            // Reassemble the second batch of fragments (重组剩余的数据包)
            for (; j < rx_count; j++) {
                udpdk_reassemble(rx_mbuf_table[j], UDPDK_PORT_RX, UDPDK_QUEUE_RX, qconf, cur_tsc);
            }

            // Effectively flush the packets to exchange buffers
            for (i = 0; i < UDPDK_NUM_SOCKETS_MAX; i++) {
                if (exch_zone_desc->slots[i].used) {
                    udpdk_flush_rx_queue(i);
                }
            }

            // Free death row
            rte_ip_frag_free_death_row(&qconf->death_row, UDPDK_PREFETCH_OFFSET);
        }
    }

    // Exit directly to avoid returning in the application main (as we forked)
    RTE_LOG(INFO, POLLBODY, "Polling process exiting.\n");
    exit(0);
}
