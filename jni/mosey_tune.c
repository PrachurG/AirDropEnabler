/*
 * mosey_tune.c — Pure user-space helper for AirDropEnabler (Quick Share <-> AirDrop)
 *
 * Zero kernel/vendor/system modifications. Built for Android ARM64 (NDK + libz).
 *
 * Subcommands:
 *   dump-flags
 *     Locates the device's Mosey Phenotype snapshot dynamically via
 *     com.google.android.mosey's storage-info.pb and prints decoded flags.
 *
 *   patch-flags <id>=<type>:<val> [...]
 *     Atomically patches the device's Mosey Phenotype snapshot while preserving
 *     all existing flags, experiment tokens, ownership, permissions, and SELinux
 *     context. Types: b (bool 0/1), i (int64/uint64 varint), s (string).
 *
 *   set-rate <preamble> <bw> <nss> <mcs>
 *     Sends NL80211_CMD_VENDOR (OUI 0x001a11, subcmd 15) to wonder0 to raise
 *     wondertap's rate-adaptation ceiling (e.g. VHT MCS 9 = 866.7 Mbps PHY or
 *     HE MCS 11 = 1201 Mbps PHY instead of wonder.ko's hardcoded VHT MCS 7).
 *
 *   promote
 *     Promotes com.google.android.mosey and mosey_server out of Android's
 *     throttled /background cgroups into top-app (all CPU cores + unthrottled I/O)
 *     and renices them to -10.
 *
 *   watch-net <preamble> <bw> <nss> <mcs> [txqlen]
 *     Event-driven RTNL (NETLINK_ROUTE / RTMGRP_LINK) daemon (0% idle CPU).
 *     Within <1ms of wonder0 or mosey0 coming UP, applies set-rate, raises
 *     mosey0 txqueuelen, disables IPv6 DAD on mosey0, and promotes Mosey to top-app.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <zlib.h>

#define STORAGE_INFO_PATH "/data/data/com.google.android.mosey/files/phenotype_storage_info/shared/storage-info.pb"
#define PHENOTYPE_SHARED_ROOT "/data/user/0/com.google.android.gms/app_phenotype_shared"
#define MOSEY_CFG_NEEDLE "mosey_app_android#com.google.android.mosey"

#define WONDER_VENDOR_ID 0x001a11u
#define WONDER_SUBCMD_SET_TX_RATE_MASK 15u
#define WONDER_ATTR_TX_RATE_PREAMBLE 1
#define WONDER_ATTR_TX_RATE_BW 2
#define WONDER_ATTR_TX_RATE_NSS 3
#define WONDER_ATTR_TX_RATE_MCS 4

/* ---------- Byte buffer helper ---------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf_t;

static int buf_reserve(buf_t *b, size_t extra) {
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap * 2 : 4096;
    while (ncap < b->len + extra) ncap *= 2;
    uint8_t *p = realloc(b->data, ncap);
    if (!p) return -1;
    b->data = p;
    b->cap = ncap;
    return 0;
}

static int buf_append(buf_t *b, const void *src, size_t n) {
    if (buf_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int buf_push_u8(buf_t *b, uint8_t v) {
    return buf_append(b, &v, 1);
}

static int buf_push_varint(buf_t *b, uint64_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v) byte |= 0x80u;
        if (buf_push_u8(b, byte) != 0) return -1;
    } while (v);
    return 0;
}

static int read_varint(const uint8_t *data, size_t len, size_t *pos, uint64_t *out) {
    uint64_t val = 0;
    unsigned shift = 0;
    while (*pos < len && shift < 64) {
        uint8_t b = data[(*pos)++];
        val |= ((uint64_t)(b & 0x7fu)) << shift;
        if ((b & 0x80u) == 0) {
            *out = val;
            return 0;
        }
        shift += 7;
    }
    return -1;
}

static uint8_t *read_entire_file(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0 || st.st_size > 16 * 1024 * 1024) {
        close(fd);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = malloc(sz ? sz : 1);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t off = 0;
    while (off < sz) {
        ssize_t r = read(fd, buf + off, sz - off);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        off += (size_t)r;
    }
    close(fd);
    *out_len = sz;
    return buf;
}

/* ---------- Base64URL encoding (matching Android Base64.URL_SAFE) ---------- */

static void b64url_encode(const uint8_t *in, size_t len, char *out) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t i = 0, o = 0;
    while (i < len) {
        uint32_t a = in[i++];
        uint32_t b = (i < len) ? in[i++] : 0;
        uint32_t c = (i < len) ? in[i++] : 0;
        size_t rem = (i > len) ? (i - len) : 0;
        /* compute how many real input bytes were consumed in this triad */
        (void)rem;
        uint32_t triple = (a << 16) | (b << 8) | c;
        out[o++] = tbl[(triple >> 18) & 0x3fu];
        out[o++] = tbl[(triple >> 12) & 0x3fu];
        out[o++] = tbl[(triple >> 6) & 0x3fu];
        out[o++] = tbl[triple & 0x3fu];
    }
    size_t mod = len % 3;
    if (mod == 1) {
        out[o - 2] = '=';
        out[o - 1] = '=';
    } else if (mod == 2) {
        out[o - 1] = '=';
    }
    out[o] = '\0';
}

/* ---------- Locate Mosey Phenotype .pb dynamically ---------- */

static int extract_storage_secret(uint8_t *secret_out, size_t *secret_len) {
    size_t sz = 0;
    uint8_t *raw = read_entire_file(STORAGE_INFO_PATH, &sz);
    if (!raw) return -1;

    size_t pos = 0;
    int found = 0;
    while (pos < sz) {
        uint64_t tag = 0;
        if (read_varint(raw, sz, &pos, &tag) != 0) break;
        uint64_t field = tag >> 3;
        uint64_t wire = tag & 7u;
        if (wire == 2) {
            uint64_t l = 0;
            if (read_varint(raw, sz, &pos, &l) != 0 || pos + l > sz) break;
            if (field == 1 && l > 0 && l <= 64) {
                memcpy(secret_out, raw + pos, (size_t)l);
                *secret_len = (size_t)l;
                found = 1;
                break;
            }
            pos += (size_t)l;
        } else if (wire == 0) {
            uint64_t dummy;
            if (read_varint(raw, sz, &pos, &dummy) != 0) break;
        } else if (wire == 1) {
            pos += 8;
        } else if (wire == 5) {
            pos += 4;
        } else {
            break;
        }
    }
    free(raw);
    return found ? 0 : -1;
}

static int file_header_contains(const char *path, const char *needle) {
    size_t sz = 0;
    uint8_t *raw = read_entire_file(path, &sz);
    if (!raw) return 0;
    int match = 0;
    if (sz > 12) {
        size_t pos = 8;
        uint64_t hlen = 0;
        if (read_varint(raw, sz, &pos, &hlen) == 0 && pos + hlen <= sz) {
            if (memmem(raw + pos, (size_t)hlen, needle, strlen(needle)) != NULL) {
                match = 1;
            }
        }
    }
    free(raw);
    return match;
}

static int find_mosey_pb(char *path_out, size_t path_cap) {
    uint8_t secret[64];
    size_t secret_len = 0;
    if (extract_storage_secret(secret, &secret_len) != 0) {
        fprintf(stderr, "mosey_tune: failed to read %s\n", STORAGE_INFO_PATH);
        return -1;
    }

    char dir_b64[128];
    b64url_encode(secret, secret_len, dir_b64);

    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s/%s", PHENOTYPE_SHARED_ROOT, dir_b64);

    DIR *d = opendir(dir_path);
    if (!d) {
        fprintf(stderr, "mosey_tune: cannot open %s: %s\n", dir_path, strerror(errno));
        return -1;
    }

    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen < 4 || strcmp(de->d_name + nlen - 3, ".pb") != 0) continue;
        char candidate[1024];
        snprintf(candidate, sizeof(candidate), "%s/%s", dir_path, de->d_name);
        if (file_header_contains(candidate, MOSEY_CFG_NEEDLE)) {
            snprintf(path_out, path_cap, "%s", candidate);
            found = 1;
            break;
        }
    }
    closedir(d);
    if (!found) {
        fprintf(stderr, "mosey_tune: no Mosey snapshot in %s\n", dir_path);
        return -1;
    }
    return 0;
}

/* ---------- Phenotype snapshot decode / merge / encode ---------- */

typedef struct {
    uint64_t id;
    uint8_t type; /* 0=false, 1=true, 2=varint, 3=double(8B), 4=string, 5=bytes */
    uint64_t uval;
    uint8_t raw8[8];
    uint8_t *blob;
    size_t blen;
} pflag_t;

static int cmp_pflag(const void *a, const void *b) {
    const pflag_t *fa = (const pflag_t *)a;
    const pflag_t *fb = (const pflag_t *)b;
    if (fa->id < fb->id) return -1;
    if (fa->id > fb->id) return 1;
    return 0;
}

static void free_pflags(pflag_t *flags, size_t n) {
    for (size_t i = 0; i < n; i++) free(flags[i].blob);
    free(flags);
}

static int raw_inflate(const uint8_t *in, size_t in_len, buf_t *out) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -15) != Z_OK) return -1;
    zs.next_in = (Bytef *)in;
    zs.avail_in = (uInt)in_len;

    uint8_t tmp[4096];
    int ret;
    do {
        zs.next_out = tmp;
        zs.avail_out = sizeof(tmp);
        ret = inflate(&zs, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&zs);
            return -1;
        }
        size_t produced = sizeof(tmp) - zs.avail_out;
        if (produced && buf_append(out, tmp, produced) != 0) {
            inflateEnd(&zs);
            return -1;
        }
    } while (ret != Z_STREAM_END);

    inflateEnd(&zs);
    return 0;
}

static int raw_deflate(const uint8_t *in, size_t in_len, buf_t *out) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return -1;
    }
    zs.next_in = (Bytef *)in;
    zs.avail_in = (uInt)in_len;

    uint8_t tmp[4096];
    int ret;
    do {
        zs.next_out = tmp;
        zs.avail_out = sizeof(tmp);
        ret = deflate(&zs, Z_FINISH);
        if (ret == Z_STREAM_ERROR) {
            deflateEnd(&zs);
            return -1;
        }
        size_t produced = sizeof(tmp) - zs.avail_out;
        if (produced && buf_append(out, tmp, produced) != 0) {
            deflateEnd(&zs);
            return -1;
        }
    } while (ret != Z_STREAM_END);

    deflateEnd(&zs);
    return 0;
}

static int decode_snapshot(const uint8_t *raw, size_t sz,
                           uint8_t prefix_out[8],
                           const uint8_t **hdr_ptr, size_t *hdr_len_out,
                           pflag_t **flags_out, size_t *nflags_out) {
    if (sz < 12) return -1;
    memcpy(prefix_out, raw, 8);
    size_t pos = 8;
    uint64_t hlen = 0;
    if (read_varint(raw, sz, &pos, &hlen) != 0 || pos + hlen > sz) return -1;
    *hdr_ptr = raw + pos;
    *hdr_len_out = (size_t)hlen;
    pos += (size_t)hlen;

    uint64_t zlen = 0;
    if (read_varint(raw, sz, &pos, &zlen) != 0 || pos + zlen > sz) return -1;

    buf_t dec = {0};
    if (raw_inflate(raw + pos, (size_t)zlen, &dec) != 0) {
        free(dec.data);
        return -1;
    }

    size_t j = 0;
    uint64_t count = 0;
    if (read_varint(dec.data, dec.len, &j, &count) != 0 || count > 100000) {
        free(dec.data);
        return -1;
    }

    pflag_t *flags = calloc((size_t)count + 1, sizeof(pflag_t));
    if (!flags) {
        free(dec.data);
        return -1;
    }

    uint64_t cur_id = 0;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t tag = 0;
        if (read_varint(dec.data, dec.len, &j, &tag) != 0) goto fail;
        uint8_t ftype = (uint8_t)(tag & 7u);
        cur_id += (tag >> 3);
        flags[i].id = cur_id;
        flags[i].type = ftype;
        if (ftype == 0 || ftype == 1) {
            /* boolean encoded in type */
        } else if (ftype == 2) {
            if (read_varint(dec.data, dec.len, &j, &flags[i].uval) != 0) goto fail;
        } else if (ftype == 3) {
            if (j + 8 > dec.len) goto fail;
            memcpy(flags[i].raw8, dec.data + j, 8);
            j += 8;
        } else if (ftype == 4 || ftype == 5) {
            uint64_t slen = 0;
            if (read_varint(dec.data, dec.len, &j, &slen) != 0 || j + slen > dec.len) goto fail;
            flags[i].blob = malloc((size_t)slen + 1);
            if (!flags[i].blob) goto fail;
            memcpy(flags[i].blob, dec.data + j, (size_t)slen);
            flags[i].blob[slen] = '\0';
            flags[i].blen = (size_t)slen;
            j += (size_t)slen;
        } else {
            goto fail;
        }
    }

    free(dec.data);
    *flags_out = flags;
    *nflags_out = (size_t)count;
    return 0;

fail:
    free(dec.data);
    free_pflags(flags, (size_t)count);
    return -1;
}

static int flag_equals(const pflag_t *a, const pflag_t *b) {
    if (a->id != b->id || a->type != b->type) return 0;
    if (a->type == 2) return a->uval == b->uval;
    if (a->type == 3) return memcmp(a->raw8, b->raw8, 8) == 0;
    if (a->type == 4 || a->type == 5) {
        return a->blen == b->blen && (a->blen == 0 || memcmp(a->blob, b->blob, a->blen) == 0);
    }
    return 1;
}

static int cmd_dump_flags(void) {
    char pb_path[1024];
    if (find_mosey_pb(pb_path, sizeof(pb_path)) != 0) return 1;
    printf("path=%s\n", pb_path);

    size_t sz = 0;
    uint8_t *raw = read_entire_file(pb_path, &sz);
    if (!raw) return 1;

    uint8_t prefix[8];
    const uint8_t *hdr = NULL;
    size_t hlen = 0;
    pflag_t *flags = NULL;
    size_t nflags = 0;
    if (decode_snapshot(raw, sz, prefix, &hdr, &hlen, &flags, &nflags) != 0) {
        fprintf(stderr, "mosey_tune: decode failed\n");
        free(raw);
        return 1;
    }

    printf("count=%zu\n", nflags);
    for (size_t i = 0; i < nflags; i++) {
        pflag_t *f = &flags[i];
        if (f->type == 0) printf("  %llu = false\n", (unsigned long long)f->id);
        else if (f->type == 1) printf("  %llu = true\n", (unsigned long long)f->id);
        else if (f->type == 2) printf("  %llu = %llu\n", (unsigned long long)f->id, (unsigned long long)f->uval);
        else if (f->type == 3) {
            double dv;
            memcpy(&dv, f->raw8, 8);
            printf("  %llu = %g\n", (unsigned long long)f->id, dv);
        } else if (f->type == 4) printf("  %llu = \"%s\"\n", (unsigned long long)f->id, (char *)f->blob);
        else printf("  %llu = <bytes:%zu>\n", (unsigned long long)f->id, f->blen);
    }

    free_pflags(flags, nflags);
    free(raw);
    return 0;
}

static int parse_override(const char *arg, pflag_t *out) {
    memset(out, 0, sizeof(*out));
    const char *eq = strchr(arg, '=');
    if (!eq) return -1;
    const char *col = strchr(eq + 1, ':');
    if (!col || col != eq + 2) return -1;

    char *endp = NULL;
    out->id = strtoull(arg, &endp, 10);
    if (endp != eq || out->id == 0) return -1;

    char t = eq[1];
    const char *val = col + 1;
    if (t == 'b') {
        if (strcmp(val, "1") == 0 || strcmp(val, "true") == 0) out->type = 1;
        else if (strcmp(val, "0") == 0 || strcmp(val, "false") == 0) out->type = 0;
        else return -1;
    } else if (t == 'i') {
        out->type = 2;
        out->uval = strtoull(val, &endp, 10);
        if (*endp != '\0') return -1;
    } else if (t == 's') {
        out->type = 4;
        out->blen = strlen(val);
        out->blob = malloc(out->blen + 1);
        if (!out->blob) return -1;
        memcpy(out->blob, val, out->blen + 1);
    } else {
        return -1;
    }
    return 0;
}

static int cmd_patch_flags(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: mosey_tune patch-flags <id>=<b|i|s>:<val> [...]\n");
        return 1;
    }

    pflag_t *ov = calloc((size_t)argc, sizeof(pflag_t));
    if (!ov) return 1;
    for (int i = 0; i < argc; i++) {
        if (parse_override(argv[i], &ov[i]) != 0) {
            fprintf(stderr, "mosey_tune: invalid override: %s\n", argv[i]);
            free_pflags(ov, (size_t)argc);
            return 1;
        }
    }

    char pb_path[1024];
    if (find_mosey_pb(pb_path, sizeof(pb_path)) != 0) {
        free_pflags(ov, (size_t)argc);
        return 1;
    }

    struct stat st;
    if (stat(pb_path, &st) != 0) {
        free_pflags(ov, (size_t)argc);
        return 1;
    }
    char selinux_ctx[256] = {0};
    ssize_t selinux_len = getxattr(pb_path, "security.selinux", selinux_ctx, sizeof(selinux_ctx) - 1);

    size_t sz = 0;
    uint8_t *raw = read_entire_file(pb_path, &sz);
    if (!raw) {
        free_pflags(ov, (size_t)argc);
        return 1;
    }

    uint8_t prefix[8];
    const uint8_t *hdr = NULL;
    size_t hlen = 0;
    pflag_t *flags = NULL;
    size_t nflags = 0;
    if (decode_snapshot(raw, sz, prefix, &hdr, &hlen, &flags, &nflags) != 0) {
        fprintf(stderr, "mosey_tune: decode failed for %s\n", pb_path);
        free(raw);
        free_pflags(ov, (size_t)argc);
        return 1;
    }

    /* Grow array to accommodate any new flags */
    pflag_t *merged = realloc(flags, (nflags + (size_t)argc + 1) * sizeof(pflag_t));
    if (!merged) {
        free_pflags(flags, nflags);
        free(raw);
        free_pflags(ov, (size_t)argc);
        return 1;
    }
    flags = merged;

    int changed = 0;
    for (int i = 0; i < argc; i++) {
        int found = 0;
        for (size_t j = 0; j < nflags; j++) {
            if (flags[j].id == ov[i].id) {
                found = 1;
                if (!flag_equals(&flags[j], &ov[i])) {
                    free(flags[j].blob);
                    flags[j] = ov[i];
                    ov[i].blob = NULL; /* transferred */
                    changed = 1;
                }
                break;
            }
        }
        if (!found) {
            flags[nflags++] = ov[i];
            ov[i].blob = NULL; /* transferred */
            changed = 1;
        }
    }
    free_pflags(ov, (size_t)argc);

    if (!changed) {
        printf("unchanged: %s (%zu flags)\n", pb_path, nflags);
        free_pflags(flags, nflags);
        free(raw);
        return 0;
    }

    qsort(flags, nflags, sizeof(pflag_t), cmp_pflag);

    buf_t plain = {0};
    if (buf_push_varint(&plain, nflags) != 0) goto err;
    uint64_t prev_id = 0;
    for (size_t i = 0; i < nflags; i++) {
        uint64_t delta = flags[i].id - prev_id;
        prev_id = flags[i].id;
        if (buf_push_varint(&plain, (delta << 3) | flags[i].type) != 0) goto err;
        if (flags[i].type == 2) {
            if (buf_push_varint(&plain, flags[i].uval) != 0) goto err;
        } else if (flags[i].type == 3) {
            if (buf_append(&plain, flags[i].raw8, 8) != 0) goto err;
        } else if (flags[i].type == 4 || flags[i].type == 5) {
            if (buf_push_varint(&plain, flags[i].blen) != 0) goto err;
            if (flags[i].blen && buf_append(&plain, flags[i].blob, flags[i].blen) != 0) goto err;
        }
    }

    buf_t zout = {0};
    if (raw_deflate(plain.data, plain.len, &zout) != 0) {
        free(zout.data);
        goto err;
    }

    buf_t out = {0};
    if (buf_append(&out, prefix, 8) != 0 ||
        buf_push_varint(&out, hlen) != 0 ||
        buf_append(&out, hdr, hlen) != 0 ||
        buf_push_varint(&out, zout.len) != 0 ||
        buf_append(&out, zout.data, zout.len) != 0) {
        free(out.data);
        free(zout.data);
        goto err;
    }
    free(zout.data);
    free(plain.data);

    char tmp_path[1040];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", pb_path);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (fd < 0) {
        fprintf(stderr, "mosey_tune: open %s failed: %s\n", tmp_path, strerror(errno));
        free(out.data);
        free_pflags(flags, nflags);
        free(raw);
        return 1;
    }
    size_t woff = 0;
    while (woff < out.len) {
        ssize_t w = write(fd, out.data + woff, out.len - woff);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            free(out.data);
            free_pflags(flags, nflags);
            free(raw);
            return 1;
        }
        woff += (size_t)w;
    }
    fsync(fd);
    fchown(fd, st.st_uid, st.st_gid);
    fchmod(fd, st.st_mode & 0777);
    close(fd);

    if (selinux_len > 0) {
        setxattr(tmp_path, "security.selinux", selinux_ctx, (size_t)selinux_len, 0);
    }

    if (rename(tmp_path, pb_path) != 0) {
        fprintf(stderr, "mosey_tune: rename failed: %s\n", strerror(errno));
        unlink(tmp_path);
        free(out.data);
        free_pflags(flags, nflags);
        free(raw);
        return 1;
    }

    printf("patched: %s (%zu flags, %zu bytes)\n", pb_path, nflags, out.len);
    free(out.data);
    free_pflags(flags, nflags);
    free(raw);
    return 0;

err:
    free(plain.data);
    free_pflags(flags, nflags);
    free(raw);
    return 1;
}

/* ---------- NL80211 Generic Netlink: set wonder0 TX rate mask ---------- */

static struct nlattr *nla_put_raw(uint8_t *buf, size_t *off, uint16_t type,
                                  const void *data, size_t len) {
    struct nlattr *nla = (struct nlattr *)(buf + *off);
    nla->nla_type = type;
    nla->nla_len = (uint16_t)(NLA_HDRLEN + len);
    if (len && data) memcpy((uint8_t *)nla + NLA_HDRLEN, data, len);
    size_t aligned = NLA_ALIGN(nla->nla_len);
    if (aligned > nla->nla_len) {
        memset((uint8_t *)nla + nla->nla_len, 0, aligned - nla->nla_len);
    }
    *off += aligned;
    return nla;
}

static int nl_send_and_ack(int sock, uint8_t *msg, size_t len, uint8_t *resp, size_t resp_cap, ssize_t *resp_len) {
    struct sockaddr_nl dst;
    memset(&dst, 0, sizeof(dst));
    dst.nl_family = AF_NETLINK;

    if (sendto(sock, msg, len, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
        return -errno;
    }

    ssize_t r = recv(sock, resp, resp_cap, 0);
    if (r < 0) return -errno;
    if (resp_len) *resp_len = r;

    struct nlmsghdr *nlh = (struct nlmsghdr *)resp;
    if (nlh->nlmsg_type == NLMSG_ERROR && r >= (ssize_t)(NLMSG_HDRLEN + sizeof(struct nlmsgerr))) {
        struct nlmsgerr *err = (struct nlmsgerr *)NLMSG_DATA(nlh);
        return err->error; /* 0 on ACK, negative errno on error */
    }
    return 0;
}

static int resolve_nl80211_family(int sock) {
    uint8_t req[256];
    memset(req, 0, sizeof(req));
    struct nlmsghdr *nlh = (struct nlmsghdr *)req;
    struct genlmsghdr *genl = (struct genlmsghdr *)(req + NLMSG_HDRLEN);

    nlh->nlmsg_type = GENL_ID_CTRL;
    nlh->nlmsg_flags = NLM_F_REQUEST;
    nlh->nlmsg_seq = 1;
    nlh->nlmsg_pid = (uint32_t)getpid();
    genl->cmd = CTRL_CMD_GETFAMILY;
    genl->version = 1;

    size_t off = NLMSG_HDRLEN + GENL_HDRLEN;
    nla_put_raw(req, &off, CTRL_ATTR_FAMILY_NAME, "nl80211", 8);
    nlh->nlmsg_len = (uint32_t)off;

    uint8_t resp[4096];
    ssize_t rlen = 0;
    int rc = nl_send_and_ack(sock, req, off, resp, sizeof(resp), &rlen);
    if (rc < 0) return rc;

    struct nlmsghdr *rnlh = (struct nlmsghdr *)resp;
    if (rlen < (ssize_t)(NLMSG_HDRLEN + GENL_HDRLEN)) return -EPROTO;

    size_t roff = NLMSG_HDRLEN + GENL_HDRLEN;
    size_t end = rnlh->nlmsg_len;
    if (end > (size_t)rlen) end = (size_t)rlen;
    while (roff + NLA_HDRLEN <= end) {
        struct nlattr *na = (struct nlattr *)(resp + roff);
        if (na->nla_len < NLA_HDRLEN || roff + na->nla_len > end) break;
        if ((na->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID && na->nla_len >= NLA_HDRLEN + 2) {
            uint16_t fam = 0;
            memcpy(&fam, (uint8_t *)na + NLA_HDRLEN, 2);
            return (int)fam;
        }
        roff += NLA_ALIGN(na->nla_len);
    }
    return -ENOENT;
}

static int apply_wonder_tx_rate_mask(uint32_t preamble, uint16_t bw, uint8_t nss, uint8_t mcs) {
    unsigned int ifidx = if_nametoindex("wonder0");
    if (ifidx == 0) return -ENODEV;

    int sock = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    if (sock < 0) return -errno;

    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    int fam = resolve_nl80211_family(sock);
    if (fam < 0) {
        close(sock);
        return fam;
    }

    uint8_t req[512];
    memset(req, 0, sizeof(req));
    struct nlmsghdr *nlh = (struct nlmsghdr *)req;
    struct genlmsghdr *genl = (struct genlmsghdr *)(req + NLMSG_HDRLEN);

    nlh->nlmsg_type = (uint16_t)fam;
    nlh->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
    nlh->nlmsg_seq = 2;
    nlh->nlmsg_pid = (uint32_t)getpid();
    genl->cmd = NL80211_CMD_VENDOR;
    genl->version = 1;

    size_t off = NLMSG_HDRLEN + GENL_HDRLEN;
    uint32_t ifidx32 = (uint32_t)ifidx;
    uint32_t vid = WONDER_VENDOR_ID;
    uint32_t subcmd = WONDER_SUBCMD_SET_TX_RATE_MASK;

    nla_put_raw(req, &off, NL80211_ATTR_IFINDEX, &ifidx32, sizeof(ifidx32));
    nla_put_raw(req, &off, NL80211_ATTR_VENDOR_ID, &vid, sizeof(vid));
    nla_put_raw(req, &off, NL80211_ATTR_VENDOR_SUBCMD, &subcmd, sizeof(subcmd));

    /* NL80211_ATTR_VENDOR_DATA is NLA_UNSPEC/NLA_BINARY (do NOT set NLA_F_NESTED) */
    size_t vdata_start = off;
    struct nlattr *vdata = nla_put_raw(req, &off, NL80211_ATTR_VENDOR_DATA, NULL, 0);
    nla_put_raw(req, &off, WONDER_ATTR_TX_RATE_PREAMBLE, &preamble, sizeof(preamble));
    nla_put_raw(req, &off, WONDER_ATTR_TX_RATE_BW, &bw, sizeof(bw));
    nla_put_raw(req, &off, WONDER_ATTR_TX_RATE_NSS, &nss, sizeof(nss));
    nla_put_raw(req, &off, WONDER_ATTR_TX_RATE_MCS, &mcs, sizeof(mcs));
    vdata->nla_len = (uint16_t)(off - vdata_start);

    nlh->nlmsg_len = (uint32_t)off;

    uint8_t resp[512];
    int rc = nl_send_and_ack(sock, req, off, resp, sizeof(resp), NULL);
    close(sock);
    return rc;
}

/* ---------- Process cgroup promotion & mosey0 interface tuning ---------- */

static void write_str_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return;
    ssize_t unused = write(fd, val, strlen(val));
    (void)unused;
    close(fd);
}

static void unfreeze_pid_cgroup(pid_t pid) {
    char cgfile[64];
    snprintf(cgfile, sizeof(cgfile), "/proc/%d/cgroup", (int)pid);
    FILE *fp = fopen(cgfile, "r");
    if (!fp) return;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "0::", 3) == 0) {
            char *p = line + 3;
            size_t len = strlen(p);
            while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r')) p[--len] = '\0';
            if (len > 0 && p[0] == '/') {
                char fpath[640];
                snprintf(fpath, sizeof(fpath), "/sys/fs/cgroup%s/cgroup.freeze", p);
                write_str_file(fpath, "0");
            }
            break;
        }
    }
    fclose(fp);
}

static void promote_pid(pid_t pid) {
    char pstr[32];
    snprintf(pstr, sizeof(pstr), "%d", (int)pid);
    unfreeze_pid_cgroup(pid);
    write_str_file("/dev/cpuset/top-app/cgroup.procs", pstr);
    write_str_file("/dev/cpuctl/top-app/cgroup.procs", pstr);
    write_str_file("/dev/blkio/cgroup.procs", pstr);
    /* Also move all threads (TIDs) in case the process was partially split */
    char tpath[64];
    snprintf(tpath, sizeof(tpath), "/proc/%d/task", (int)pid);
    DIR *td = opendir(tpath);
    if (td) {
        struct dirent *de;
        while ((de = readdir(td)) != NULL) {
            if (!isdigit((unsigned char)de->d_name[0])) continue;
            pid_t tid = (pid_t)atoi(de->d_name);
            if (tid > 0) setpriority(PRIO_PROCESS, (id_t)tid, -10);
        }
        closedir(td);
    }
    setpriority(PRIO_PROCESS, (id_t)pid, -10);
}

static int promote_mosey_procs(void) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 1) continue;
        char cpath[64];
        snprintf(cpath, sizeof(cpath), "/proc/%d/cmdline", (int)pid);
        int fd = open(cpath, O_RDONLY);
        if (fd < 0) continue;
        char cmd[256];
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n <= 0) continue;
        cmd[n] = '\0';
        if (strcmp(cmd, "com.google.android.mosey") == 0 ||
            strstr(cmd, "mosey_server") != NULL) {
            promote_pid(pid);
            count++;
        }
    }
    closedir(d);
    return count;
}

static void tune_mosey0_iface(int txqlen) {
    if (txqlen > 0) {
        int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (s >= 0) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "mosey0");
            ifr.ifr_qlen = txqlen;
            ioctl(s, SIOCSIFTXQLEN, &ifr);
            close(s);
        }
    }
    write_str_file("/proc/sys/net/ipv6/conf/mosey0/dad_transmits", "0");
    write_str_file("/proc/sys/net/ipv6/conf/mosey0/accept_dad", "0");
    write_str_file("/proc/sys/net/ipv6/conf/mosey0/optimistic_dad", "1");
}

/* ---------- Event-driven RTNL link watcher (0% idle CPU) ---------- */

static int cmd_watch_net(uint32_t pre, uint16_t bw, uint8_t nss, uint8_t mcs, int txqlen) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    int sock = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (sock < 0) {
        fprintf(stderr, "mosey_tune: rtnl socket failed: %s\n", strerror(errno));
        return 1;
    }

    struct sockaddr_nl sa;
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = RTMGRP_LINK;
    if (bind(sock, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "mosey_tune: rtnl bind failed: %s\n", strerror(errno));
        close(sock);
        return 1;
    }

    /* Apply immediately if interfaces already exist */
    if (if_nametoindex("wonder0") != 0) {
        apply_wonder_tx_rate_mask(pre, bw, nss, mcs);
        promote_mosey_procs();
    }
    if (if_nametoindex("mosey0") != 0) {
        tune_mosey0_iface(txqlen);
        promote_mosey_procs();
    }

    int wonder_applied = 0;
    int mosey_applied = 0;
    uint8_t buf[8192];

    for (;;) {
        ssize_t len = recv(sock, buf, sizeof(buf), 0);
        if (len < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOBUFS) continue;
            sleep(1);
            continue;
        }
        for (struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
             NLMSG_OK(nlh, (unsigned int)len);
             nlh = NLMSG_NEXT(nlh, len)) {
            if (nlh->nlmsg_type != RTM_NEWLINK && nlh->nlmsg_type != RTM_DELLINK) continue;
            if (nlh->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifinfomsg))) continue;

            struct ifinfomsg *ifi = (struct ifinfomsg *)NLMSG_DATA(nlh);
            int rtalen = (int)IFLA_PAYLOAD(nlh);
            const char *ifname = NULL;

            for (struct rtattr *rta = IFLA_RTA(ifi); RTA_OK(rta, rtalen); rta = RTA_NEXT(rta, rtalen)) {
                if (rta->rta_type == IFLA_IFNAME) {
                    ifname = (const char *)RTA_DATA(rta);
                    break;
                }
            }
            if (!ifname) continue;

            if (strcmp(ifname, "wonder0") == 0) {
                if (nlh->nlmsg_type == RTM_DELLINK || !(ifi->ifi_flags & IFF_UP)) {
                    wonder_applied = 0;
                } else if (!wonder_applied) {
                    int rc = apply_wonder_tx_rate_mask(pre, bw, nss, mcs);
                    fprintf(stderr, "watch-net: wonder0 UP -> set-rate(%u,%u,%u,%u) rc=%d\n",
                            pre, bw, nss, mcs, rc);
                    if (rc == 0) wonder_applied = 1;
                    promote_mosey_procs();
                }
            } else if (strcmp(ifname, "mosey0") == 0) {
                if (nlh->nlmsg_type == RTM_DELLINK || !(ifi->ifi_flags & IFF_UP)) {
                    mosey_applied = 0;
                } else if (!mosey_applied) {
                    tune_mosey0_iface(txqlen);
                    /* Re-apply rate mask once mosey0 is up in case wonder0 restarted */
                    if (if_nametoindex("wonder0") != 0) {
                        int rc = apply_wonder_tx_rate_mask(pre, bw, nss, mcs);
                        fprintf(stderr, "watch-net: mosey0 UP -> set-rate(%u,%u,%u,%u) rc=%d txqlen=%d\n",
                                pre, bw, nss, mcs, rc, txqlen);
                    }
                    promote_mosey_procs();
                    mosey_applied = 1;
                }
            }
        }
    }
    close(sock);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "Usage:\n"
                "  %s dump-flags\n"
                "  %s patch-flags <id>=<b|i|s>:<val> [...]\n"
                "  %s set-rate <preamble> <bw> <nss> <mcs>\n"
                "  %s promote\n"
                "  %s watch-net <preamble> <bw> <nss> <mcs> [txqlen]\n",
                argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "dump-flags") == 0) {
        return cmd_dump_flags();
    } else if (strcmp(argv[1], "patch-flags") == 0) {
        return cmd_patch_flags(argc - 2, argv + 2);
    } else if (strcmp(argv[1], "set-rate") == 0) {
        if (argc != 6) {
            fprintf(stderr, "Usage: %s set-rate <preamble> <bw> <nss> <mcs>\n", argv[0]);
            return 1;
        }
        uint32_t pre = (uint32_t)strtoul(argv[2], NULL, 10);
        uint16_t bw = (uint16_t)strtoul(argv[3], NULL, 10);
        uint8_t nss = (uint8_t)strtoul(argv[4], NULL, 10);
        uint8_t mcs = (uint8_t)strtoul(argv[5], NULL, 10);
        int rc = apply_wonder_tx_rate_mask(pre, bw, nss, mcs);
        if (rc == 0) {
            printf("set-rate ok: preamble=%u bw=%u nss=%u mcs=%u\n", pre, bw, nss, mcs);
            return 0;
        }
        fprintf(stderr, "set-rate failed: %d (%s)\n", rc, strerror(-rc));
        return 1;
    } else if (strcmp(argv[1], "promote") == 0) {
        int n = promote_mosey_procs();
        printf("promoted %d process(es)\n", n);
        return 0;
    } else if (strcmp(argv[1], "watch-net") == 0) {
        if (argc < 6) {
            fprintf(stderr, "Usage: %s watch-net <preamble> <bw> <nss> <mcs> [txqlen]\n", argv[0]);
            return 1;
        }
        uint32_t pre = (uint32_t)strtoul(argv[2], NULL, 10);
        uint16_t bw = (uint16_t)strtoul(argv[3], NULL, 10);
        uint8_t nss = (uint8_t)strtoul(argv[4], NULL, 10);
        uint8_t mcs = (uint8_t)strtoul(argv[5], NULL, 10);
        int txqlen = (argc >= 7) ? atoi(argv[6]) : 4096;
        return cmd_watch_net(pre, bw, nss, mcs, txqlen);
    }

    fprintf(stderr, "Unknown subcommand: %s\n", argv[1]);
    return 1;
}
