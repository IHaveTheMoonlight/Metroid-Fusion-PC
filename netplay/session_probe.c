/*
 * session_probe.c -- two-process recomp-net delay-sync session over a relay.
 *
 * This is deliberately below the gbarecomp game layer: it links only recomp-net
 * and drives `rnet_session_create` + `rnet_session_start_lan` + pump/admit,
 * which is exactly the transport the GBA netplay runtime uses. It exists to
 * prove that a single-port transparent UDP relay is compatible with
 * rnet_transport.c's exact-source-address peer filter.
 *
 * Each process prints a deterministic digest of every published input row.
 * Both peers must print the same digest after the same number of admitted
 * ticks, otherwise the relay duplicated, reordered or lost input.
 *
 * Exit codes: 0 ok, 2 usage, 3 create/start failure, 4 timeout,
 *             5 input desync, 6 peer left, 7 bad publication.
 */
#include <recomp_net/recomp_net.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct Probe {
    int slot;
    unsigned ticks;
    unsigned admitted;
    unsigned publishes;
    rnet_u32 digest;
    int digest_valid;
    int running_printed;
    int transfer_started;
    int transfer_done;
    unsigned transfer_bytes;
    rnet_u8 *transfer_buf;
    int failed;
    const char *error;
} Probe;

static void fail(Probe *p, const char *error)
{
    if (!p->failed) {
        p->failed = 1;
        p->error = error;
    }
}

static void sample_local(rnet_u32 tick, RNetInputSample *out, void *ctx)
{
    Probe *p = (Probe *)ctx;
    rnet_u16 buttons = (rnet_u16)(((tick * 3u) + (unsigned)p->slot) & 0x3ffu);
    memset(out, 0, sizeof(*out));
    out->tick = tick;
    out->size = 2;
    out->bytes[0] = (rnet_u8)(buttons & 0xffu);
    out->bytes[1] = (rnet_u8)(buttons >> 8);
    out->valid = 1;
}

static void fnv_u8(rnet_u32 *hash, rnet_u8 value)
{
    *hash ^= value;
    *hash *= 16777619u;
}

static void publish(rnet_u32 tick, const RNetInputSample *rows, int slots, void *ctx)
{
    Probe *p = (Probe *)ctx;
    rnet_u32 hash = 2166136261u;
    int i;
    if (slots != 2 || rows == NULL) {
        fail(p, "publish did not deliver two seats");
        return;
    }
    fnv_u8(&hash, (rnet_u8)tick);
    fnv_u8(&hash, (rnet_u8)(tick >> 8));
    fnv_u8(&hash, (rnet_u8)(tick >> 16));
    fnv_u8(&hash, (rnet_u8)(tick >> 24));
    for (i = 0; i < slots; ++i) {
        rnet_u16 n;
        int b;
        if (!rows[i].valid) {
            fail(p, "a published seat was invalid");
            return;
        }
        n = rows[i].size;
        fnv_u8(&hash, (rnet_u8)(n & 0xffu));
        fnv_u8(&hash, (rnet_u8)(n >> 8));
        for (b = 0; b < (int)n; ++b) {
            fnv_u8(&hash, rows[i].bytes[b]);
        }
    }
    p->digest = hash;
    p->digest_valid = 1;
    p->publishes++;
}

static int parse_unsigned(const char *text, unsigned *out)
{
    char *end = NULL;
    unsigned long value;
    if (!text || !*text) {
        return 0;
    }
    value = strtoul(text, &end, 0);
    if (!end || *end != '\0' || value > 0xfffffffful) {
        return 0;
    }
    *out = (unsigned)value;
    return 1;
}

/*
 * One step of the launch-sized state barrier. Slot 0 sends, slot 1 receives;
 * both compare every byte. This is the same STATE_BEGIN/CHUNK/ACK path the
 * GBA startup uses for the guest save upload and host boot snapshot, so it
 * exercises multi-hundred-datagram bursts through the relay, not just the
 * small input packets.
 *
 * Returns 1 when finished, 0 while waiting, -1 on failure.
 */
static int transfer_step(RNetSession *session, Probe *probe)
{
    rnet_u8 op = 0;
    rnet_u8 slot = 0;
    const void *data = NULL;
    size_t size = 0;

    if (probe->slot == 0 && !probe->transfer_started) {
        if (rnet_session_state_begin(session, RNET_STATE_OP_BOOT, 0, probe->transfer_buf,
                                     probe->transfer_bytes) != 0) {
            fail(probe, "state_begin(BOOT) failed");
            return -1;
        }
        probe->transfer_started = 1;
    }
    if (!rnet_session_state_take_ready(session, &op, &slot, &data, &size)) {
        return 0;
    }
    if (op != RNET_STATE_OP_BOOT || slot != 0 || size != probe->transfer_bytes ||
        data == NULL || memcmp(data, probe->transfer_buf, size) != 0) {
        fail(probe, "state transfer bytes or header differ");
        return -1;
    }
    rnet_session_state_finish(session, 0);
    probe->transfer_done = 1;
    return 1;
}

static void finish_transfer(RNetSession *session, Probe *probe)
{
    const rnet_u8 neutral[2] = {0, 0};
    (void)probe;
    /* Same barrier the game's GbaNetplayStartup::finish uses after a LOAD /
     * BOOT transfer: controller time restarts from zero on both peers. */
    rnet_session_hard_resync(session);
    rnet_session_prime_delay_inputs(session, neutral, sizeof(neutral));
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s --slot 0|1 --session N --bind HOST:PORT --peer HOST:PORT\n"
            "          [--delay 2..20] [--ticks N] [--timeout-ms N]\n"
            "          [--transfer-bytes N]\n",
            argv0);
}

int main(int argc, char **argv)
{
    Probe probe;
    RNetConfig config;
    RNetHostVTable host;
    RNetSession *session;
    const char *bind_text = NULL;
    const char *peer_text = NULL;
    unsigned session_id = 0;
    unsigned delay = 6;
    unsigned ticks = 90;
    unsigned timeout_ms = 30000;
    struct timespec started;
    int i;

    memset(&probe, 0, sizeof(probe));
    probe.slot = -1;
    for (i = 1; i < argc; ++i) {
        const char *key = argv[i];
        const char *value = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(key, "--slot") && value) {
            probe.slot = atoi(value);
            ++i;
        } else if (!strcmp(key, "--session") && value) {
            if (!parse_unsigned(value, &session_id)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(key, "--bind") && value) {
            bind_text = value;
            ++i;
        } else if (!strcmp(key, "--peer") && value) {
            peer_text = value;
            ++i;
        } else if (!strcmp(key, "--delay") && value) {
            if (!parse_unsigned(value, &delay)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(key, "--ticks") && value) {
            if (!parse_unsigned(value, &ticks)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(key, "--timeout-ms") && value) {
            if (!parse_unsigned(value, &timeout_ms)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else if (!strcmp(key, "--transfer-bytes") && value) {
            if (!parse_unsigned(value, &probe.transfer_bytes)) {
                usage(argv[0]);
                return 2;
            }
            ++i;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if ((probe.slot != 0 && probe.slot != 1) || !session_id || !bind_text ||
        !peer_text || delay < 2 || delay > 20 || ticks == 0) {
        usage(argv[0]);
        return 2;
    }
    probe.ticks = ticks;
    if (probe.transfer_bytes > 8u * 1024u * 1024u) {
        fprintf(stderr, "probe: transfer-bytes exceeds the 8 MiB state cap\n");
        return 2;
    }
    if (probe.transfer_bytes) {
        unsigned i;
        probe.transfer_buf = (rnet_u8 *)malloc(probe.transfer_bytes);
        if (!probe.transfer_buf) {
            fprintf(stderr, "probe: cannot allocate transfer buffer\n");
            return 2;
        }
        for (i = 0; i < probe.transfer_bytes; ++i) {
            probe.transfer_buf[i] = (rnet_u8)((i * 131u + 17u) & 0xffu);
        }
    }

    rnet_config_init_defaults(&config);
    config.slot_count = 2;
    config.local_slot = (rnet_u8)probe.slot;
    config.input_delay = (rnet_u8)delay;
    config.session_id = (rnet_u32)session_id;
    config.occupied_mask = 3;

    memset(&host, 0, sizeof(host));
    host.sample_local = sample_local;
    host.publish = publish;
    host.ctx = &probe;

    session = rnet_session_create(&config, &host);
    if (!session) {
        fprintf(stderr, "probe: rnet_session_create failed\n");
        free(probe.transfer_buf);
        return 3;
    }
    if (rnet_session_start_lan(session, bind_text, peer_text) != 0) {
        fprintf(stderr, "probe: rnet_session_start_lan(%s, %s) failed\n", bind_text, peer_text);
        rnet_session_destroy(session);
        free(probe.transfer_buf);
        return 3;
    }

    clock_gettime(CLOCK_MONOTONIC, &started);
    while (probe.admitted < probe.ticks) {
        struct timespec now;
        long elapsed_ms;
        rnet_session_pump(session);
        if (probe.failed) {
            break;
        }
        if (rnet_session_is_running(session)) {
            if (!probe.running_printed) {
                probe.running_printed = 1;
                printf("RUNNING slot=%d delay=%u\n", probe.slot, delay);
                fflush(stdout);
            }
            if (probe.transfer_bytes && !probe.transfer_done) {
                const int status = transfer_step(session, &probe);
                if (status < 0) {
                    break;
                }
                if (status > 0) {
                    finish_transfer(session, &probe);
                    printf("TRANSFER slot=%d bytes=%u ok\n", probe.slot, probe.transfer_bytes);
                    fflush(stdout);
                    continue;
                }
            } else {
                rnet_u32 tick = rnet_session_sim_tick(session);
                if (rnet_session_try_admit(session, tick)) {
                    rnet_session_advance(session);
                    probe.admitted++;
                    continue; /* do not sleep after a forward */
                }
            }
            if (rnet_session_input_desync(session, NULL, NULL, NULL)) {
                fail(&probe, "recomp-net reported an input desync");
                break;
            }
        }
        if (rnet_session_peer_disconnected(session, 15000u)) {
            fail(&probe, "peer left or went silent");
            break;
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed_ms = (now.tv_sec - started.tv_sec) * 1000L +
                     (now.tv_nsec - started.tv_nsec) / 1000000L;
        if (elapsed_ms >= (long)timeout_ms) {
            fail(&probe, "timed out before the requested tick count");
            break;
        }
        (void)rnet_session_wait_recv(session, 1);
    }

    {
        RNetSessionStats stats;
        memset(&stats, 0, sizeof(stats));
        rnet_session_get_stats(session, &stats);
        printf("STATS slot=%d admitted=%u publishes=%u sim_tick=%u delay=%u rx=%u "
               "admit_ok=%u last_rx_age_ms=%llu desync=%d\n",
               probe.slot, probe.admitted, probe.publishes, stats.sim_tick, stats.delay,
               stats.packets_rx, stats.admit_ok_count,
               (unsigned long long)stats.last_peer_rx_age_ms, stats.input_desync);
        if (probe.failed) {
            printf("ERROR slot=%d %s\n", probe.slot, probe.error ? probe.error : "unknown");
            fflush(stdout);
            rnet_session_send_bye(session);
            rnet_session_destroy(session);
            free(probe.transfer_buf);
            if (probe.error && strstr(probe.error, "desync")) {
                return 5;
            }
            if (probe.error && strstr(probe.error, "peer")) {
                return 6;
            }
            return 4;
        }
        if (probe.admitted != probe.ticks || !probe.digest_valid) {
            printf("ERROR slot=%d incomplete probe\n", probe.slot);
            fflush(stdout);
            rnet_session_send_bye(session);
            rnet_session_destroy(session);
            free(probe.transfer_buf);
            return 7;
        }
        printf("OK slot=%d ticks=%u publishes=%u hash=%08x\n", probe.slot,
               probe.admitted, probe.publishes, probe.digest);
        fflush(stdout);
    }

    (void)rnet_session_send_bye(session);
    rnet_session_pump(session);
    rnet_session_destroy(session);
    free(probe.transfer_buf);
    return 0;
}
