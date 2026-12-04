//
// Created by leoll2 on 10/4/20.
// Copyright (c) 2020 Leonardo Lai. All rights reserved.
//
// Options:
//  -f <func>  : function ('ping' or 'pong')
//

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <udpdk_api.h>

#define PORT_PING 10000
#define PORT_PONG 10001
#define IP_PONG "192.168.1.220"
#define MAX_SAMPLES 100000

typedef enum {
    PING,
    PONG
} app_mode;

static app_mode     mode = PING;
static volatile int app_alive = 1;
static int          log_enabled = 0;
static int          rate_stat = 0;
static char        *log_file;
static FILE        *log;
static unsigned     delay = 1000;
static unsigned     samples[MAX_SAMPLES];
static unsigned     n_samples = 0;
static const char  *progname;

static void signal_handler(int signum)
{
    printf("Caught signal %d in pingpong main process\n", signum);
    udpdk_interrupt(signum);
    app_alive = 0;
}

static void ping_body(void)
{
    struct sockaddr_in servaddr, destaddr;
    struct timespec    ts, ts_msg, ts_now;
    int                n;

    printf("PING mode\n");

    // Open log file
    if (log_enabled) {
        log = fopen(log_file, "w");
        if (log == NULL) {
            printf("Error opening log file: %s\n", log_file);
        }
    }

    // Create a socket
    int sock;
    if ((sock = udpdk_socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        fprintf(stderr, "Ping: socket creation failed");
        return;
    }
    // Bind it
    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(PORT_PING);
    if (udpdk_bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
        fprintf(stderr, "bind failed");
        return;
    }

    while (app_alive) {
        // Send ping
        if (!log_enabled)
            printf("Sending ping\n");
        destaddr.sin_family = AF_INET;
        destaddr.sin_addr.s_addr = inet_addr(IP_PONG);
        destaddr.sin_port = htons(PORT_PONG);
        clock_gettime(CLOCK_REALTIME, &ts);
        ssize_t sent = udpdk_sendto(sock, (void *)&ts, sizeof(struct timespec), 0,
            (const struct sockaddr *)&destaddr, sizeof(destaddr));
        if (sent < 0) {
            printf("sendto ping failed, sent=%zd\n", sent);
            continue;
        }

        // Get pong response
        n = udpdk_recvfrom(sock, (void *)&ts_msg, sizeof(struct timespec), 0, NULL, NULL);
        if (n > 0) {
            clock_gettime(CLOCK_REALTIME, &ts_now);
            ts.tv_sec = ts_now.tv_sec - ts_msg.tv_sec;
            ts.tv_nsec = ts_now.tv_nsec - ts_msg.tv_nsec;
            if (ts.tv_nsec < 0) {
                ts.tv_nsec += 1000000000;
                ts.tv_sec--;
            }
            if (log_enabled) {
                samples[n_samples++] = (int)ts.tv_sec * 1000000000 + (int)ts.tv_nsec;
            } else {
                printf("Received pong; delta = %d.%09d seconds\n", (int)ts.tv_sec, (int)ts.tv_nsec);
            }
        }

        usleep(delay);
    }

    udpdk_close(sock);
}

static void pong_body(void)
{
    int                sock, n;
    struct sockaddr_in servaddr, cliaddr;
    struct timespec    ts_msg;

    printf("PONG mode\n");

    // Create a socket
    if ((sock = udpdk_socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        fprintf(stderr, "Pong: socket creation failed");
        return;
    }
    // Bind it
    memset(&servaddr, 0, sizeof(servaddr));
    memset(&cliaddr, 0, sizeof(cliaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(PORT_PONG);
    if (udpdk_bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
        fprintf(stderr, "Pong: bind failed");
        return;
    }

    while (app_alive) {
        // Bounce incoming packets
        int len = sizeof(cliaddr);
        n = udpdk_recvfrom(sock, (void *)&ts_msg, sizeof(struct timespec), 0, (struct sockaddr *)&cliaddr, &len);
        if (n > 0) {
            char     ip_str[INET6_ADDRSTRLEN];
            uint16_t port;

            struct sockaddr_in *s = (struct sockaddr_in *)&cliaddr;
            inet_ntop(AF_INET, &s->sin_addr, ip_str, sizeof(ip_str));
            port = ntohs(s->sin_port);

            printf("Received ping from %s:%d; send ts = %ld.%09ld\n", ip_str, port, ts_msg.tv_sec, ts_msg.tv_nsec);
            ssize_t sent = udpdk_sendto(sock, (void *)&ts_msg, sizeof(struct timespec), 0, (const struct sockaddr *)&cliaddr, len);
            if (sent < 0) {
                printf("sendto pong failed, sent=%zd\n", sent);
            }
        }
    }

    udpdk_close(sock);
}

static void sender_rate_stat(void)
{
    struct sockaddr_in servaddr, destaddr;
    struct timespec    ts_start, ts_now, ts_last_stat;
    uint64_t           total_bytes_sent = 0;
    uint64_t           total_pkt_sent = 0;
    uint64_t           last_stat_bytes = 0;
    uint64_t           last_stat_packets = 0;
    char               buffer[1472];

    printf("rate test sender\n");
    printf("    Target address: %s:%d\n", IP_PONG, PORT_PONG);
    printf("    Packet size: %zu bytes\n", sizeof(buffer));

    int sock = udpdk_socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        fprintf(stderr, "Sender: socket creation failed\n");
        return;
    }

    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(PORT_PING);

    if (udpdk_bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
        fprintf(stderr, "Sender: bind failed\n");
        return;
    }

    memset(&destaddr, 0, sizeof(destaddr));
    destaddr.sin_family = AF_INET;
    destaddr.sin_addr.s_addr = inet_addr(IP_PONG);
    destaddr.sin_port = htons(PORT_PONG);

    memset(buffer, 'A', sizeof(buffer));

    clock_gettime(CLOCK_MONOTONIC, &ts_start);
    ts_last_stat = ts_start;

    printf("Starting rate test...\n");

    while (app_alive) {
        ssize_t sent = udpdk_sendto(sock, buffer, sizeof(buffer), 0,
            (const struct sockaddr *)&destaddr, sizeof(destaddr));

        if (sent < 0) {
            printf("sendto failed, sent=%zd\n", sent);
            continue;
        }

        total_bytes_sent += sent;
        total_pkt_sent++;

        /* 让速率统计线程化（剥离出收发线程），速率会更高，固定时间统计会增加系统调用耗时 */
        if (total_pkt_sent - last_stat_packets > rate_stat) {
            clock_gettime(CLOCK_MONOTONIC, &ts_now);

            double   interval_sec = (ts_now.tv_sec - ts_last_stat.tv_sec) + (ts_now.tv_nsec - ts_last_stat.tv_nsec) / 1e9;
            uint64_t interval_packets = total_pkt_sent - last_stat_packets;
            uint64_t interval_bytes = total_bytes_sent - last_stat_bytes;
            double   instant_pps = interval_packets / interval_sec;
            double   instant_mbps = (interval_bytes * 8.0) / (interval_sec * 1e6);

            double total_elapsed = (ts_now.tv_sec - ts_start.tv_sec) + (ts_now.tv_nsec - ts_start.tv_nsec) / 1e9;
            double avg_pps = total_pkt_sent / total_elapsed;
            double avg_mbps = (total_bytes_sent * 8.0) / (total_elapsed * 1e6);

            printf("Instant: %.2f Mbps, %.2f pps | Avg: %.2f Mbps, %.2f pps | "
                   "Interval: %.4fs, packets: %lu, bytes: %lu | Total: %lu packets, %lu bytes\n",
                    instant_mbps, instant_pps, avg_mbps, avg_pps,
                    interval_sec, interval_packets, interval_bytes,
                    total_pkt_sent, total_bytes_sent);

            last_stat_bytes = total_bytes_sent;
            last_stat_packets = total_pkt_sent;
            ts_last_stat = ts_now;
        }

        if (delay > 0) {
            usleep(delay);
        }
    }

    udpdk_close(sock);
    printf("Rate test completed.\n");
}

static void receiver_rate_stat(void)
{
    struct sockaddr_in servaddr, cliaddr;
    struct timespec    ts_start, ts_now, ts_last_stat;
    uint64_t           total_bytes_received = 0;
    uint64_t           total_pkt_recved = 0;
    uint64_t           last_stat_bytes = 0;
    uint64_t           last_stat_packets = 0;
    double             instant_pps = 0;
    double             instant_mbps = 0;
    char               buffer[9600];
    char               ip_str[INET6_ADDRSTRLEN];

    printf("rate test receiver\n");
    printf("    Listening on port %d\n", PORT_PONG);

    int sock = udpdk_socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        fprintf(stderr, "Receiver: socket creation failed\n");
        return;
    }

    memset(&servaddr, 0, sizeof(servaddr));
    servaddr.sin_family = AF_INET;
    servaddr.sin_addr.s_addr = INADDR_ANY;
    servaddr.sin_port = htons(PORT_PONG);

    if (udpdk_bind(sock, (const struct sockaddr *)&servaddr, sizeof(servaddr)) < 0) {
        fprintf(stderr, "Receiver: bind failed\n");
        return;
    }

    clock_gettime(CLOCK_MONOTONIC, &ts_start);
    ts_last_stat = ts_start;

    printf("Ready to receive traffic...\n");

    while (app_alive) {
        socklen_t len = sizeof(cliaddr);
        int       n = udpdk_recvfrom(sock, buffer, sizeof(buffer), 0, (struct sockaddr *)&cliaddr, &len);

        if (n < 0) {
            printf("recvfrom failed, n=%d\n", n);
            continue;
        }

        total_bytes_received += n;
        total_pkt_recved++;

        /* 让速率统计线程化（剥离出收发线程），速率会更高，固定时间统计会增加系统调用耗时 */
        if (total_pkt_recved - last_stat_packets > rate_stat) {
            clock_gettime(CLOCK_MONOTONIC, &ts_now);

            double interval_sec = (ts_now.tv_sec - ts_last_stat.tv_sec) + (ts_now.tv_nsec - ts_last_stat.tv_nsec) / 1e9;

            uint64_t interval_packets = total_pkt_recved - last_stat_packets;
            uint64_t interval_bytes = total_bytes_received - last_stat_bytes;

            instant_pps = interval_packets / interval_sec;
            instant_mbps = (interval_bytes * 8) / (interval_sec * 1e6);

            double total_elapsed = (ts_now.tv_sec - ts_start.tv_sec) + (ts_now.tv_nsec - ts_start.tv_nsec) / 1e9;
            double avg_pps = total_pkt_recved / total_elapsed;
            double avg_mbps = (total_bytes_received * 8) / (total_elapsed * 1e6);

            printf("Instant: %.2f Mbps, %.2f pps | Avg: %.2f Mbps, %.2f pps | "
                   "Interval: %.4fs, packets: %lu, bytes: %lu\n",
                instant_mbps, instant_pps, avg_mbps, avg_pps,
                interval_sec, interval_packets, interval_bytes);

            last_stat_bytes = total_bytes_received;
            last_stat_packets = total_pkt_recved;
            ts_last_stat = ts_now;
        }
    }

    udpdk_close(sock);
    printf("Rate test receiver stopped.\n");
}

static void usage(void)
{
    printf("%s -c CONFIG -f FUNCTION \n"
           " -c CONFIG: .ini configuration file\n"
           " -f FUNCTION: 'ping' or 'pong'\n"
           " -d DELAY: delay (microseconds) between two ping invocations\n",
        progname);
}

static int parse_app_args(int argc, char *argv[])
{
    int c;

    progname = argv[0];

    while ((c = getopt(argc, argv, "c:f:d:l:r:")) != -1) {
        switch (c) {
        case 'c':
            // this is for the .ini cfg file needed by DPDK, not by the app
            break;
        case 'f':
            if (strcmp(optarg, "ping") == 0) {
                mode = PING;
            } else if (strcmp(optarg, "pong") == 0) {
                mode = PONG;
            } else {
                fprintf(stderr, "Unsupported function %s (must be 'ping' or 'pong')\n", optarg);
                return -1;
            }
            break;
        case 'd':
            delay = atoi(optarg);
            break;
        case 'l':
            log_enabled = 1;
            log_file = strdup(optarg);
            log = fopen(log_file, "w");
            if (log == NULL) {
                printf("Error opening log file: %s\n", log_file);
            }
            break;
        case 'r':
            rate_stat = atoi(optarg);
            break;
        default:
            fprintf(stderr, "Unknown option `-%c'.\n", optopt);
            usage();
            return -1;
        }
    }
    return 0;
}

int main(int argc, char *argv[])
{
    int retval;

    // Register signals for shutdown
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);

    // Initialize UDPDK
    retval = udpdk_init(argc, argv);
    if (retval < 0) {
        goto pingpong_end;
    }
    printf("App: UDPDK Intialized\n");

    // Parse app-specific arguments
    printf("Parsing app arguments...\n");
    retval = parse_app_args(argc, argv);
    if (retval != 0) {
        goto pingpong_end;
    }

    if (mode == PING) {
        rate_stat ? sender_rate_stat() : ping_body();
    } else {
        rate_stat ? receiver_rate_stat() : pong_body();
    }

pingpong_end:
    if (log_enabled) {
        printf("Dumping %d samples to log...\n", n_samples);
        for (unsigned i = 0; i < n_samples; ++i)
            fprintf(log, "%d\n", samples[i]);
        printf("Closing log...\n");
        fclose(log);
    }
    udpdk_interrupt(0);
    udpdk_cleanup();
    return 0;
}
