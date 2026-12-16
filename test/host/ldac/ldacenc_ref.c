/*
 * Reference LDAC encoder: the stock ldacBT_* API of an unmodified libldac
 * checkout, used the way the Android A2DP source uses it (one call per 128
 * PCM frames at every rate, the library encodes a frame once it holds one:
 * every call at 44.1 and 48 kHz, every second call at 88.2 and 96 kHz,
 * whose frames are 256 PCM frames; it packs the frames into packets for one
 * 2-DH5 baseband packet). Writes the frames of all complete packets back to
 * back
 * (each with its 3-octet LDAC frame header, no media payload header) and,
 * with --index, one line per frame: "<frame> <packet> <octets>".
 *
 *   ldacenc_ref --rate 44100|48000|88200|96000 --level hq|sq|mq --fmt s16|s24|s32
 *               [--alter <packet>:<+1|-1>]... [--index <file>] <in.pcm> <out.ldac>
 *   ldacenc_ref --check-index <file>...
 *
 * --alter: before the first frame of packet <packet> (counted from 0) ask
 * the library for one quality step up (+1) or down (-1) with
 * ldacBT_alter_eqmid_priority(). It is issued in the call after the one
 * that returned packet <packet> - 1, that is at a packet boundary, the only
 * place where the stock layer switches straight to the frame length of the
 * new quality mode. The tool checks that this held: every frame it writes
 * must have one of the five table lengths and every packet must hold
 * frames of one length only, as many as fit; otherwise it fails.
 *
 * Input: interleaved stereo; s16 = 16-bit little endian, s24 = packed 24-bit
 * little endian, s32 = 32-bit little endian (full scale). A trailing part
 * of less than 128 frames, the half of a frame that was fed at 88.2 or
 * 96 kHz, and the frames of a last, incomplete packet are not encoded / not
 * written.
 *
 * --check-index: validate index files written by this tool (table lengths,
 * one length per packet, frame counts per packet, consecutive numbering).
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ldacBT.h"

#define MAX_ALTERS   64
#define PKT_OCTETS   661   /* 679 - 18: frame octets per packet of the stock layer */

static const int s_table[5] = { 330, 220, 164, 132, 110 };

static int table_index(int len)
{
    for (int i = 0; i < 5; i++) {
        if (s_table[i] == len) {
            return i;
        }
    }
    return -1;
}

static int usage(void)
{
    fprintf(stderr,
            "usage: ldacenc_ref --rate 44100|48000|88200|96000 --level hq|sq|mq --fmt s16|s24|s32\n"
            "                   [--alter <packet>:<+1|-1>]... [--index <file>] <in.pcm> <out.ldac>\n"
            "       ldacenc_ref --check-index <file>...\n");
    return 2;
}

static int check_index(const char *path)
{
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "%s: %s\n", path, strerror(errno));
        return 1;
    }
    long frame, packet, len;
    long expect_frame = 0, cur_packet = -1, cur_len = 0, in_packet = 0, packets = 0;
    int rc = 0;
    while (fscanf(f, "%ld %ld %ld", &frame, &packet, &len) == 3) {
        if (frame != expect_frame++) {
            fprintf(stderr, "%s: frame %ld out of sequence\n", path, frame);
            rc = 1;
            break;
        }
        if (table_index((int)len) < 0) {
            fprintf(stderr, "%s: frame %ld has %ld octets, not a table length\n", path, frame, len);
            rc = 1;
            break;
        }
        if (packet != cur_packet) {
            if (cur_packet >= 0 && in_packet != PKT_OCTETS / cur_len) {
                fprintf(stderr, "%s: packet %ld has %ld frames of %ld octets\n", path, cur_packet, in_packet, cur_len);
                rc = 1;
                break;
            }
            if (packet != cur_packet + 1) {
                fprintf(stderr, "%s: packet %ld out of sequence\n", path, packet);
                rc = 1;
                break;
            }
            cur_packet = packet;
            cur_len = len;
            in_packet = 0;
            packets++;
        } else if (len != cur_len) {
            fprintf(stderr, "%s: packet %ld mixes frame lengths\n", path, packet);
            rc = 1;
            break;
        }
        in_packet++;
    }
    if (rc == 0 && cur_packet >= 0 && in_packet != PKT_OCTETS / cur_len) {
        fprintf(stderr, "%s: last packet %ld has %ld frames of %ld octets\n", path, cur_packet, in_packet, cur_len);
        rc = 1;
    }
    if (rc == 0 && expect_frame == 0) {
        fprintf(stderr, "%s: empty\n", path);
        rc = 1;
    }
    fclose(f);
    if (rc == 0) {
        printf("%s: %ld frames in %ld packets, all of table lengths\n", path, expect_frame, packets);
    }
    return rc;
}

int main(int argc, char *argv[])
{
    int rate = 0, eqmid = -1, wl = 0;
    LDACBT_SMPL_FMT_T fmt = LDACBT_SMPL_FMT_S16;
    long alter_pkt[MAX_ALTERS];
    int alter_dir[MAX_ALTERS];
    int n_alter = 0;
    const char *index_path = NULL;
    int i;

    if (argc >= 2 && strcmp(argv[1], "--check-index") == 0) {
        int rc = argc > 2 ? 0 : usage();
        for (i = 2; i < argc; i++) {
            rc |= check_index(argv[i]);
        }
        return rc;
    }

    for (i = 1; i < argc - 2; i++) {
        if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc - 2) {
            rate = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc - 2) {
            const char *l = argv[++i];
            eqmid = strcmp(l, "hq") == 0 ? LDACBT_EQMID_HQ : strcmp(l, "sq") == 0 ? LDACBT_EQMID_SQ
                  : strcmp(l, "mq") == 0 ? LDACBT_EQMID_MQ : -1;
        } else if (strcmp(argv[i], "--fmt") == 0 && i + 1 < argc - 2) {
            const char *s = argv[++i];
            if (strcmp(s, "s16") == 0) {
                fmt = LDACBT_SMPL_FMT_S16;
                wl = 2;
            } else if (strcmp(s, "s24") == 0) {
                fmt = LDACBT_SMPL_FMT_S24;
                wl = 3;
            } else if (strcmp(s, "s32") == 0) {
                fmt = LDACBT_SMPL_FMT_S32;
                wl = 4;
            }
        } else if (strcmp(argv[i], "--alter") == 0 && i + 1 < argc - 2 && n_alter < MAX_ALTERS) {
            char *end;
            alter_pkt[n_alter] = strtol(argv[++i], &end, 10);
            if (*end != ':' || (strcmp(end + 1, "+1") != 0 && strcmp(end + 1, "-1") != 0) || alter_pkt[n_alter] < 1) {
                return usage();
            }
            alter_dir[n_alter] = strcmp(end + 1, "+1") == 0 ? LDACBT_EQMID_INC_QUALITY : LDACBT_EQMID_INC_CONNECTION;
            n_alter++;
        } else if (strcmp(argv[i], "--index") == 0 && i + 1 < argc - 2) {
            index_path = argv[++i];
        } else {
            return usage();
        }
    }
    const int rate_ok = rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
    if (i != argc - 2 || !rate_ok || eqmid < 0 || wl == 0) {
        return usage();
    }

    FILE *in = fopen(argv[argc - 2], "rb");
    FILE *out = fopen(argv[argc - 1], "wb");
    FILE *idx = index_path ? fopen(index_path, "w") : NULL;
    if (in == NULL || out == NULL || (index_path && idx == NULL)) {
        perror("fopen");
        return 1;
    }

    HANDLE_LDAC_BT h = ldacBT_get_handle();
    if (h == NULL) {
        fprintf(stderr, "ldacBT_get_handle failed\n");
        return 1;
    }
    /* Any MTU at or above the required minimum gives the same packing. */
    if (ldacBT_init_handle_encode(h, 679, eqmid, LDACBT_CHANNEL_MODE_STEREO, fmt, rate) != 0) {
        fprintf(stderr, "ldacBT_init_handle_encode failed: 0x%x\n", (unsigned)ldacBT_get_error_code(h));
        return 1;
    }

    const size_t chunk = (size_t)LDACBT_ENC_LSU * 2u * (size_t)wl;
    unsigned char *pcm = malloc(chunk);
    unsigned char stream[1024];
    long frames_out = 0, packets_out = 0, calls = 0;
    int boundary = 1;   /* the transport buffer is empty: start, or the last call returned a packet */
    int rc = 0;

    while (fread(pcm, 1, chunk, in) == chunk) {
        for (int a = 0; a < n_alter; a++) {
            if (alter_pkt[a] == packets_out && boundary) {
                if (ldacBT_alter_eqmid_priority(h, alter_dir[a]) != 0) {
                    fprintf(stderr, "alter at packet %ld refused: 0x%x\n", packets_out, (unsigned)ldacBT_get_error_code(h));
                    rc = 1;
                    goto done;
                }
                alter_pkt[a] = -1;
            }
        }
        int used = 0, len = 0, nfrm = 0;
        if (ldacBT_encode(h, pcm, &used, stream, &len, &nfrm) != 0) {
            fprintf(stderr, "ldacBT_encode failed at call %ld: 0x%x\n", calls, (unsigned)ldacBT_get_error_code(h));
            rc = 1;
            goto done;
        }
        if ((size_t)used != chunk) {
            fprintf(stderr, "ldacBT_encode took %d of %zu octets at call %ld\n", used, chunk, calls);
            rc = 1;
            goto done;
        }
        calls++;
        boundary = len > 0;
        if (len == 0) {
            continue;
        }
        /* Split the packet at the frame headers. */
        int pos = 0;
        for (int f = 0; f < nfrm; f++) {
            if (pos + 3 > len || stream[pos] != 0xAA) {
                fprintf(stderr, "packet %ld: no frame header at octet %d\n", packets_out, pos);
                rc = 1;
                goto done;
            }
            /* Header: sync (8), sampling rate (3), channel config (2), frame length - 1 (9), status (2). */
            int flen = (((stream[pos + 1] & 0x07) << 6) | (stream[pos + 2] >> 2)) + 1 + 3;
            if (table_index(flen) < 0) {
                fprintf(stderr, "packet %ld frame %d: %d octets is not a table length "
                        "(level change away from a packet boundary?)\n", packets_out, f, flen);
                rc = 1;
                goto done;
            }
            if (pos + flen > len) {
                fprintf(stderr, "packet %ld: frame %d runs past the packet\n", packets_out, f);
                rc = 1;
                goto done;
            }
            if (fwrite(stream + pos, 1, (size_t)flen, out) != (size_t)flen) {
                perror("fwrite");
                rc = 1;
                goto done;
            }
            if (idx) {
                fprintf(idx, "%ld %ld %d\n", frames_out, packets_out, flen);
            }
            frames_out++;
            pos += flen;
        }
        if (pos != len) {
            fprintf(stderr, "packet %ld: %d octets after the last frame\n", packets_out, len - pos);
            rc = 1;
            goto done;
        }
        packets_out++;
    }
    for (int a = 0; a < n_alter; a++) {
        if (alter_pkt[a] >= 0) {
            fprintf(stderr, "alter at packet %ld not reached\n", alter_pkt[a]);
            rc = 1;
        }
    }

done:
    ldacBT_close_handle(h);
    ldacBT_free_handle(h);
    free(pcm);
    fclose(in);
    if (fclose(out) != 0 || (idx && fclose(idx) != 0)) {
        perror("fclose");
        rc = 1;
    }
    if (rc == 0) {
        printf("%ld calls, %ld frames in %ld packets\n", calls, frames_out, packets_out);
    }
    return rc;
}
