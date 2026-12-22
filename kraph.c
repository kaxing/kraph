#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ONLY_JPEG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#include "vendor/stb_image.h"

#define NANOSVG_IMPLEMENTATION
#include "vendor/nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "vendor/nanosvgrast.h"

#include <webp/decode.h>

#define KRAPH_VERSION "0.0.1"
#define RAW_CHUNK_SIZE 3072

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode(const uint8_t *src, size_t len, char *dst) {
    size_t i = 0, o = 0;
#if defined(__ARM_NEON)
    const uint8x16x4_t lut = vld1q_u8_x4((const uint8_t *)B64_TABLE);
    const uint8x16_t mask63 = vdupq_n_u8(63);
    while (i + 48 <= len) {
        uint8x16x3_t in = vld3q_u8(src + i);
        uint8x16x4_t out;
        out.val[0] = vqtbl4q_u8(lut, vshrq_n_u8(in.val[0], 2));
        out.val[1] = vqtbl4q_u8(
            lut, vandq_u8(vorrq_u8(vshlq_n_u8(in.val[0], 4), vshrq_n_u8(in.val[1], 4)), mask63));
        out.val[2] = vqtbl4q_u8(
            lut, vandq_u8(vorrq_u8(vshlq_n_u8(in.val[1], 2), vshrq_n_u8(in.val[2], 6)), mask63));
        out.val[3] = vqtbl4q_u8(lut, vandq_u8(in.val[2], mask63));
        vst4q_u8((uint8_t *)(dst + o), out);
        i += 48;
        o += 64;
    }
#endif
    while (i + 3 <= len) {
        uint32_t v = ((uint32_t)src[i] << 16) | ((uint32_t)src[i + 1] << 8) | src[i + 2];
        dst[o++] = B64_TABLE[(v >> 18) & 63];
        dst[o++] = B64_TABLE[(v >> 12) & 63];
        dst[o++] = B64_TABLE[(v >> 6) & 63];
        dst[o++] = B64_TABLE[v & 63];
        i += 3;
    }
    if (i < len) {
        uint32_t v = (uint32_t)src[i] << 16;
        if (i + 1 < len) v |= (uint32_t)src[i + 1] << 8;
        dst[o++] = B64_TABLE[(v >> 18) & 63];
        dst[o++] = B64_TABLE[(v >> 12) & 63];
        dst[o++] = (i + 1 < len) ? B64_TABLE[(v >> 6) & 63] : '=';
        dst[o++] = '=';
    }
    return o;
}

static ssize_t read_up_to(int fd, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    return (ssize_t)got;
}

static int write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static bool is_png_magic(const uint8_t *buf, size_t len) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    return len >= 8 && memcmp(buf, sig, 8) == 0;
}

static bool is_gif_magic(const uint8_t *buf, size_t len) {
    return len >= 6 && (memcmp(buf, "GIF87a", 6) == 0 || memcmp(buf, "GIF89a", 6) == 0);
}

static bool is_ico_magic(const uint8_t *buf, size_t len) {
    return len >= 4 && buf[0] == 0 && buf[1] == 0 && buf[2] == 1 && buf[3] == 0;
}

static bool is_tiff_magic(const uint8_t *buf, size_t len) {
    return len >= 4 &&
           ((buf[0] == 'I' && buf[1] == 'I' && buf[2] == 42 && buf[3] == 0) ||
            (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0 && buf[3] == 42));
}

static bool is_svg_magic(const uint8_t *buf, size_t len) {
    size_t i = 0;
    if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) i = 3;
    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')) i++;
    if (len - i >= 4 && memcmp(buf + i, "<svg", 4) == 0) return true;
    if (len - i >= 5 && memcmp(buf + i, "<?xml", 5) == 0) return true;
    return false;
}

static bool is_webp_magic(const uint8_t *buf, size_t len) {
    return len >= 4 && memcmp(buf, "RIFF", 4) == 0;
}

static uint16_t rd_u16(const uint8_t *p, bool be) {
    return be ? (uint16_t)(((uint16_t)p[0] << 8) | p[1])
              : (uint16_t)(((uint16_t)p[1] << 8) | p[0]);
}

static uint32_t rd_u32(const uint8_t *p, bool be) {
    return be ? (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3])
              : (((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]);
}

static bool should_use_direct(void) {
    return !isatty(STDOUT_FILENO) || getenv("SSH_TTY") != NULL ||
           getenv("SSH_CONNECTION") != NULL;
}

static bool kitty_graphics_supported(void) {
    int tty = open("/dev/tty", O_RDWR | O_NOCTTY);
    if (tty < 0) return true;

    struct termios orig, raw;
    if (tcgetattr(tty, &orig) < 0) {
        close(tty);
        return true;
    }

    raw = orig;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(tty, TCSANOW, &raw) < 0) {
        close(tty);
        return true;
    }

    static const char query[] = "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c";
    bool supported = false;
    if (write_all(tty, query, sizeof(query) - 1) == 0) {
        char buf[256];
        size_t len = 0;
        while (len < sizeof(buf) - 1) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(tty, &rfds);
            struct timeval tv = {0, 250000};
            int ready = select(tty + 1, &rfds, NULL, NULL, &tv);
            if (ready <= 0) break;
            ssize_t n = read(tty, buf + len, sizeof(buf) - 1 - len);
            if (n <= 0) break;
            len += (size_t)n;
            buf[len] = '\0';
            if (strstr(buf, "\x1b_Gi=31;OK") != NULL) {
                supported = true;
            }
            const char *da = strstr(buf, "\x1b[?");
            if (da != NULL && strchr(da, 'c') != NULL) {
                break;
            }
        }
    }

    tcsetattr(tty, TCSANOW, &orig);
    close(tty);
    return supported;
}

static int parse_positive_int(const char *s, int *out) {
    if (!s || *s == '\0') return -1;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || *end != '\0' || v <= 0 || v > INT_MAX) return -1;
    *out = (int)v;
    return 0;
}

static int format_size_opts(char *buf, size_t cap, int cols, int rows) {
    int n = 0;
    if (cols > 0 && rows > 0) {
        n = snprintf(buf, cap, ",c=%d,r=%d", cols, rows);
    } else if (cols > 0) {
        n = snprintf(buf, cap, ",c=%d", cols);
    } else if (rows > 0) {
        n = snprintf(buf, cap, ",r=%d", rows);
    } else {
        buf[0] = '\0';
        return 0;
    }
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static int emit_chunk_frame(const char *first_hdr, bool first, bool more, bool newline,
                            const uint8_t *raw, size_t raw_len) {
    char frame[256 + 4096 + 3];
    size_t pos;
    if (first) {
        int plen = snprintf(frame, 256, "\x1b_G%s,m=%d;", first_hdr, more ? 1 : 0);
        if (plen < 0 || plen >= 256) return -1;
        pos = (size_t)plen;
    } else {
        memcpy(frame, more ? "\x1b_Gm=1;" : "\x1b_Gm=0;", 7);
        pos = 7;
    }
    if (raw_len > 0) {
        pos += b64_encode(raw, raw_len, frame + pos);
    }
    frame[pos++] = '\x1b';
    frame[pos++] = '\\';
    if (!more && newline) {
        frame[pos++] = '\n';
    }
    return write_all(STDOUT_FILENO, frame, pos);
}

static int emit_direct_chunks(const uint8_t *data, size_t len, const char *first_hdr,
                              bool newline) {
    size_t off = 0;
    bool first = true;

    while (off < len || first) {
        size_t chunk = len - off;
        if (chunk > RAW_CHUNK_SIZE) chunk = RAW_CHUNK_SIZE;
        bool more = (off + chunk) < len;
        if (emit_chunk_frame(first_hdr, first, more, newline, data + off, chunk) < 0) return -1;
        first = false;
        off += chunk;
        if (!more) break;
    }
    return 0;
}

static int stream_png_fd(int fd, const uint8_t *initial, size_t initial_len, int cols, int rows) {
    char size_opts[64];
    if (format_size_opts(size_opts, sizeof(size_opts), cols, rows) < 0) return -1;

    char hdr[160];
    int hlen = snprintf(hdr, sizeof(hdr), "a=T,f=100,t=d,q=2%s", size_opts);
    if (hlen < 0 || (size_t)hlen >= sizeof(hdr)) return -1;

    uint8_t bufs[2][RAW_CHUNK_SIZE];
    uint8_t *cur = bufs[0];
    uint8_t *nxt = bufs[1];
    size_t cur_len = 0;

    if (initial_len > 0) {
        memcpy(cur, initial, initial_len);
        cur_len = initial_len;
    }

    if (cur_len < RAW_CHUNK_SIZE) {
        ssize_t n = read_up_to(fd, cur + cur_len, RAW_CHUNK_SIZE - cur_len);
        if (n < 0) return -1;
        cur_len += (size_t)n;
    }

    bool first = true;
    for (;;) {
        ssize_t n = read_up_to(fd, nxt, RAW_CHUNK_SIZE);
        if (n < 0) return -1;
        size_t nxt_len = (size_t)n;

        bool more = nxt_len > 0;
        if (emit_chunk_frame(hdr, first, more, true, cur, cur_len) < 0) return -1;
        first = false;
        if (!more) break;

        uint8_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
        cur_len = nxt_len;
    }
    return 0;
}

static int emit_file_png(const char *path, int cols, int rows) {
    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) return -1;

    char size_opts[64];
    if (format_size_opts(size_opts, sizeof(size_opts), cols, rows) < 0) return -1;

    char frame[160 + ((PATH_MAX + 2) / 3) * 4 + 3];
    int hlen = snprintf(frame, 160, "\x1b_Ga=T,f=100,t=f,q=2%s;", size_opts);
    if (hlen < 0 || hlen >= 160) return -1;

    size_t pos = (size_t)hlen;
    pos += b64_encode((const uint8_t *)resolved, strlen(resolved), frame + pos);
    frame[pos++] = '\x1b';
    frame[pos++] = '\\';
    frame[pos++] = '\n';
    return write_all(STDOUT_FILENO, frame, pos);
}

static int emit_shm_frame(const uint8_t *pixels, size_t byte_len, const char *hdr_prefix,
                          bool newline) {
    static unsigned seq = 0;
    char name[32];
    int fd = -1;

    for (int tries = 0; tries < 16; tries++) {
        snprintf(name, sizeof(name), "/kraph-%ld-%u", (long)getpid(), seq++);
        fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd >= 0) break;
    }
    if (fd < 0) return -1;

    if (ftruncate(fd, (off_t)byte_len) < 0) {
        close(fd);
        shm_unlink(name);
        return -1;
    }

    void *addr = mmap(NULL, byte_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (addr == MAP_FAILED) {
        close(fd);
        shm_unlink(name);
        return -1;
    }

    memcpy(addr, pixels, byte_len);
    munmap(addr, byte_len);
    close(fd);

    char frame[256 + 64 + 3];
    int hlen = snprintf(frame, 256, "\x1b_G%s;", hdr_prefix);
    if (hlen < 0 || hlen >= 256) {
        shm_unlink(name);
        return -1;
    }

    size_t pos = (size_t)hlen;
    pos += b64_encode((const uint8_t *)name, strlen(name), frame + pos);
    frame[pos++] = '\x1b';
    frame[pos++] = '\\';
    if (newline) {
        frame[pos++] = '\n';
    }
    if (write_all(STDOUT_FILENO, frame, pos) < 0) {
        shm_unlink(name);
        return -1;
    }
    return 0;
}

static int emit_rgba(const uint8_t *pixels, int w, int h, int cols, int rows, bool force_direct) {
    if (w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / 4 / (size_t)h) return -1;
    size_t byte_len = (size_t)w * (size_t)h * 4;

    char size_opts[64];
    if (format_size_opts(size_opts, sizeof(size_opts), cols, rows) < 0) return -1;

    char hdr[192];
    if (!force_direct) {
        int hlen = snprintf(hdr, sizeof(hdr), "a=T,f=32,t=s,s=%d,v=%d,q=2%s", w, h, size_opts);
        if (hlen > 0 && (size_t)hlen < sizeof(hdr) &&
            emit_shm_frame(pixels, byte_len, hdr, true) == 0) {
            return 0;
        }
    }

    int hlen = snprintf(hdr, sizeof(hdr), "a=T,f=32,t=d,s=%d,v=%d,q=2%s", w, h, size_opts);
    if (hlen < 0 || (size_t)hlen >= sizeof(hdr)) return -1;

    return emit_direct_chunks(pixels, byte_len, hdr, true);
}

static int emit_gif_frames(const uint8_t *pixels, const int *delays, int w, int h, int frames,
                           int cols, int rows, bool force_direct) {
    if (w <= 0 || h <= 0 || frames <= 0 || (size_t)w > SIZE_MAX / 4 / (size_t)h) return -1;
    if (frames == 1) {
        return emit_rgba(pixels, w, h, cols, rows, force_direct);
    }

    static unsigned gif_seq = 0;
    uint32_t id = (((uint32_t)getpid() & 0xFFFFu) << 8) | (++gif_seq & 0xFFu);
    if (id == 0) id = 1;

    size_t frame_bytes = (size_t)w * (size_t)h * 4;
    char size_opts[64];
    if (format_size_opts(size_opts, sizeof(size_opts), cols, rows) < 0) return -1;

    char hdr[224];
    bool sent = false;
    if (!force_direct) {
        int hlen = snprintf(hdr, sizeof(hdr), "a=T,i=%u,f=32,t=s,s=%d,v=%d,q=2%s",
                            id, w, h, size_opts);
        if (hlen > 0 && (size_t)hlen < sizeof(hdr) &&
            emit_shm_frame(pixels, frame_bytes, hdr, false) == 0) {
            sent = true;
        }
    }
    if (!sent) {
        int hlen = snprintf(hdr, sizeof(hdr), "a=T,i=%u,f=32,t=d,s=%d,v=%d,q=2%s",
                            id, w, h, size_opts);
        if (hlen < 0 || (size_t)hlen >= sizeof(hdr)) return -1;
        if (emit_direct_chunks(pixels, frame_bytes, hdr, false) < 0) return -1;
    }

    int d0 = (delays && delays[0] > 0) ? delays[0] : 100;
    char ctrl[128];
    int clen = snprintf(ctrl, sizeof(ctrl), "\x1b_Ga=a,i=%u,r=1,z=%d,q=2;\x1b\\", id, d0);
    if (clen < 0 || (size_t)clen >= sizeof(ctrl) ||
        write_all(STDOUT_FILENO, ctrl, (size_t)clen) < 0) {
        return -1;
    }

    for (int f = 1; f < frames; f++) {
        const uint8_t *fp = pixels + (size_t)f * frame_bytes;
        int d = (delays && delays[f] > 0) ? delays[f] : 100;
        bool fsent = false;
        if (!force_direct) {
            int hlen = snprintf(hdr, sizeof(hdr), "a=f,i=%u,f=32,t=s,s=%d,v=%d,z=%d,X=1,q=2",
                                id, w, h, d);
            if (hlen > 0 && (size_t)hlen < sizeof(hdr) &&
                emit_shm_frame(fp, frame_bytes, hdr, false) == 0) {
                fsent = true;
            }
        }
        if (!fsent) {
            int hlen = snprintf(hdr, sizeof(hdr), "a=f,i=%u,f=32,t=d,s=%d,v=%d,z=%d,X=1,q=2",
                                id, w, h, d);
            if (hlen < 0 || (size_t)hlen >= sizeof(hdr)) return -1;
            if (emit_direct_chunks(fp, frame_bytes, hdr, false) < 0) return -1;
        }
    }

    clen = snprintf(ctrl, sizeof(ctrl), "\x1b_Ga=a,i=%u,s=3,v=2,q=2;\x1b\\\n", id);
    if (clen < 0 || (size_t)clen >= sizeof(ctrl)) return -1;
    return write_all(STDOUT_FILENO, ctrl, (size_t)clen);
}

static uint8_t *read_fd_rest(int fd, const uint8_t *prefix, size_t prefix_len, size_t *out_len) {
    size_t cap = 65536;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) return NULL;

    if (prefix_len > 0) memcpy(buf, prefix, prefix_len);
    size_t len = prefix_len;

    for (;;) {
        if (len == cap) {
            if (cap >= (size_t)INT_MAX) {
                free(buf);
                return NULL;
            }
            size_t next_cap = (cap > (size_t)INT_MAX / 2) ? (size_t)INT_MAX : cap * 2;
            uint8_t *tmp = (uint8_t *)realloc(buf, next_cap);
            if (!tmp) {
                free(buf);
                return NULL;
            }
            buf = tmp;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return NULL;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    *out_len = len;
    return buf;
}

static int show_gif_fd(int fd, const uint8_t *prefix, size_t prefix_len,
                       int cols, int rows, bool force_direct) {
    size_t len = 0;
    uint8_t *data = read_fd_rest(fd, prefix, prefix_len, &len);
    if (!data) {
        fprintf(stderr, "kraph: failed to read gif\n");
        return 1;
    }

    int *delays = NULL;
    int w = 0, h = 0, frames = 0, comp = 0;
    uint8_t *pixels = stbi_load_gif_from_memory(data, (int)len, &delays, &w, &h, &frames, &comp, 4);
    free(data);
    if (!pixels) {
        free(delays);
        fprintf(stderr, "kraph: failed to decode gif\n");
        return 1;
    }

    int rc = emit_gif_frames(pixels, delays, w, h, frames, cols, rows, force_direct) < 0 ? 1 : 0;
    stbi_image_free(pixels);
    free(delays);
    return rc;
}

static int show_ico_fd(int fd, const uint8_t *prefix, size_t prefix_len,
                       int cols, int rows, bool force_direct) {
    size_t len = 0;
    uint8_t *data = read_fd_rest(fd, prefix, prefix_len, &len);
    if (!data || len < 6) {
        free(data);
        fprintf(stderr, "kraph: failed to read ico\n");
        return 1;
    }

    uint16_t count = rd_u16(data + 4, false);
    if (count == 0 || 6 + (size_t)count * 16 > len) {
        free(data);
        fprintf(stderr, "kraph: invalid ico header\n");
        return 1;
    }

    uint32_t best_off = 0, best_size = 0, best_score = 0;
    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *e = data + 6 + (size_t)i * 16;
        uint32_t w = e[0] ? e[0] : 256;
        uint32_t h = e[1] ? e[1] : 256;
        uint32_t bpp = rd_u16(e + 6, false);
        uint32_t sz = rd_u32(e + 8, false);
        uint32_t off = rd_u32(e + 12, false);
        if ((size_t)off + (size_t)sz > len || sz == 0) continue;
        uint32_t score = w * h * (bpp ? bpp : 32);
        if (score >= best_score) {
            best_score = score;
            best_off = off;
            best_size = sz;
        }
    }

    if (best_size == 0) {
        free(data);
        fprintf(stderr, "kraph: empty ico\n");
        return 1;
    }

    const uint8_t *img = data + best_off;
    if (is_png_magic(img, best_size)) {
        char size_opts[64];
        char hdr[160];
        int rc = 1;
        if (format_size_opts(size_opts, sizeof(size_opts), cols, rows) == 0 &&
            snprintf(hdr, sizeof(hdr), "a=T,f=100,t=d,q=2%s", size_opts) > 0) {
            rc = emit_direct_chunks(img, best_size, hdr, true) < 0 ? 1 : 0;
        }
        free(data);
        return rc;
    }

    if (best_size < 40) {
        free(data);
        fprintf(stderr, "kraph: unsupported ico entry\n");
        return 1;
    }

    uint32_t hdr_sz = rd_u32(img, false);
    int32_t bw = (int32_t)rd_u32(img + 4, false);
    int32_t bh = (int32_t)rd_u32(img + 8, false) / 2;
    uint16_t bpp = rd_u16(img + 14, false);
    uint32_t comp = rd_u32(img + 16, false);
    if (hdr_sz < 40 || bw <= 0 || bh <= 0 || comp != 0 || (bpp != 32 && bpp != 24)) {
        free(data);
        fprintf(stderr, "kraph: unsupported ico bmp\n");
        return 1;
    }

    size_t row_stride = (((size_t)bw * bpp + 31) / 32) * 4;
    if ((size_t)hdr_sz + row_stride * (size_t)bh > best_size) {
        free(data);
        fprintf(stderr, "kraph: truncated ico bmp\n");
        return 1;
    }

    uint8_t *rgba = (uint8_t *)malloc((size_t)bw * (size_t)bh * 4);
    if (!rgba) {
        free(data);
        return 1;
    }

    const uint8_t *src = img + hdr_sz;
    for (int32_t y = 0; y < bh; y++) {
        const uint8_t *row = src + (size_t)(bh - 1 - y) * row_stride;
        uint8_t *dst = rgba + (size_t)y * (size_t)bw * 4;
        for (int32_t x = 0; x < bw; x++) {
            if (bpp == 32) {
                dst[x * 4 + 0] = row[x * 4 + 2];
                dst[x * 4 + 1] = row[x * 4 + 1];
                dst[x * 4 + 2] = row[x * 4 + 0];
                dst[x * 4 + 3] = row[x * 4 + 3];
            } else {
                dst[x * 4 + 0] = row[x * 3 + 2];
                dst[x * 4 + 1] = row[x * 3 + 1];
                dst[x * 4 + 2] = row[x * 3 + 0];
                dst[x * 4 + 3] = 255;
            }
        }
    }

    free(data);
    int rc = emit_rgba(rgba, bw, bh, cols, rows, force_direct) < 0 ? 1 : 0;
    free(rgba);
    return rc;
}

static uint32_t tiff_tag_u32(const uint8_t *data, size_t len, const uint8_t *ent, bool be,
                             uint32_t idx) {
    uint16_t type = rd_u16(ent + 2, be);
    uint32_t cnt = rd_u32(ent + 4, be);
    if (idx >= cnt) return 0;
    size_t esz = (type == 3) ? 2 : 4;
    if (cnt * esz <= 4) {
        return (type == 3) ? rd_u16(ent + 8 + idx * 2, be) : rd_u32(ent + 8, be);
    }
    uint32_t off = rd_u32(ent + 8, be);
    if ((size_t)off + (size_t)(idx + 1) * esz > len) return 0;
    return (type == 3) ? rd_u16(data + off + idx * 2, be) : rd_u32(data + off + idx * 4, be);
}

static size_t unpack_packbits(const uint8_t *src, size_t slen, uint8_t *dst, size_t dlen) {
    size_t si = 0, di = 0;
    while (si < slen && di < dlen) {
        int8_t n = (int8_t)src[si++];
        if (n >= 0) {
            size_t run = (size_t)n + 1;
            if (si + run > slen) run = slen - si;
            if (di + run > dlen) run = dlen - di;
            memcpy(dst + di, src + si, run);
            si += run;
            di += run;
        } else if (n != -128) {
            size_t run = (size_t)(1 - n);
            if (si >= slen) break;
            uint8_t v = src[si++];
            if (di + run > dlen) run = dlen - di;
            memset(dst + di, v, run);
            di += run;
        }
    }
    return di;
}

static int show_tiff_fd(int fd, const uint8_t *prefix, size_t prefix_len,
                        int cols, int rows, bool force_direct) {
    size_t len = 0;
    uint8_t *data = read_fd_rest(fd, prefix, prefix_len, &len);
    if (!data || len < 8) {
        free(data);
        fprintf(stderr, "kraph: failed to read tiff\n");
        return 1;
    }

    bool be = (data[0] == 'M');
    uint32_t ifd = rd_u32(data + 4, be);
    if ((size_t)ifd + 2 > len) {
        free(data);
        fprintf(stderr, "kraph: invalid tiff\n");
        return 1;
    }

    uint16_t nent = rd_u16(data + ifd, be);
    if ((size_t)ifd + 2 + (size_t)nent * 12 > len) {
        free(data);
        fprintf(stderr, "kraph: invalid tiff ifd\n");
        return 1;
    }

    uint32_t w = 0, h = 0, bps = 8, comp = 1, photo = 2, spp = 1, rps = 0;
    const uint8_t *ent_off = NULL, *ent_cnt = NULL;
    for (uint16_t i = 0; i < nent; i++) {
        const uint8_t *e = data + ifd + 2 + (size_t)i * 12;
        uint16_t tag = rd_u16(e, be);
        if (tag == 256) w = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 257) h = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 258) bps = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 259) comp = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 262) photo = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 273) ent_off = e;
        else if (tag == 277) spp = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 278) rps = tiff_tag_u32(data, len, e, be, 0);
        else if (tag == 279) ent_cnt = e;
    }

    if (w == 0 || h == 0 || (bps != 8 && bps != 16) || (comp != 1 && comp != 32773) ||
        (spp != 1 && spp != 3 && spp != 4) || !ent_off || !ent_cnt ||
        w > SIZE_MAX / 8 / h) {
        free(data);
        fprintf(stderr, "kraph: unsupported tiff\n");
        return 1;
    }

    if (rps == 0) rps = h;
    uint32_t nstrips = rd_u32(ent_off + 4, be);
    size_t bpc = bps / 8;
    size_t raw_size = (size_t)w * (size_t)h * spp * bpc;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) {
        free(data);
        return 1;
    }

    size_t pos = 0;
    for (uint32_t s = 0; s < nstrips && pos < raw_size; s++) {
        uint32_t soff = tiff_tag_u32(data, len, ent_off, be, s);
        uint32_t scnt = tiff_tag_u32(data, len, ent_cnt, be, s);
        if ((size_t)soff + (size_t)scnt > len) break;
        if (comp == 1) {
            size_t take = scnt < raw_size - pos ? scnt : raw_size - pos;
            memcpy(raw + pos, data + soff, take);
            pos += take;
        } else {
            pos += unpack_packbits(data + soff, scnt, raw + pos, raw_size - pos);
        }
    }
    free(data);

    uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!rgba) {
        free(raw);
        return 1;
    }

    size_t npix = (size_t)w * (size_t)h;
    size_t hi = (bpc == 2 && !be) ? 1 : 0;
    for (size_t i = 0; i < npix; i++) {
        if (spp == 4) {
            for (size_t c = 0; c < 4; c++) {
                rgba[i * 4 + c] = raw[(i * 4 + c) * bpc + hi];
            }
        } else if (spp == 3) {
            for (size_t c = 0; c < 3; c++) {
                rgba[i * 4 + c] = raw[(i * 3 + c) * bpc + hi];
            }
            rgba[i * 4 + 3] = 255;
        } else {
            uint8_t g = raw[i * bpc + hi];
            if (photo == 0) g = (uint8_t)(255 - g);
            rgba[i * 4 + 0] = g;
            rgba[i * 4 + 1] = g;
            rgba[i * 4 + 2] = g;
            rgba[i * 4 + 3] = 255;
        }
    }
    free(raw);

    int rc = emit_rgba(rgba, (int)w, (int)h, cols, rows, force_direct) < 0 ? 1 : 0;
    free(rgba);
    return rc;
}

static int show_svg_fd(int fd, const uint8_t *prefix, size_t prefix_len,
                       int cols, int rows, bool force_direct) {
    size_t len = 0;
    uint8_t *data = read_fd_rest(fd, prefix, prefix_len, &len);
    if (!data) {
        fprintf(stderr, "kraph: failed to read svg\n");
        return 1;
    }

    char *xml = (char *)realloc(data, len + 1);
    if (!xml) {
        free(data);
        return 1;
    }
    xml[len] = '\0';

    NSVGimage *img = nsvgParse(xml, "px", 96.0f);
    free(xml);
    if (!img || img->width <= 0.0f || img->height <= 0.0f) {
        if (img) nsvgDelete(img);
        fprintf(stderr, "kraph: failed to parse svg\n");
        return 1;
    }

    float scale = 1.0f;
    float max_dim = img->width > img->height ? img->width : img->height;
    if (max_dim > 1024.0f) scale = 1024.0f / max_dim;
    int w = (int)(img->width * scale + 0.5f);
    int h = (int)(img->height * scale + 0.5f);
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    NSVGrasterizer *rast = nsvgCreateRasterizer();
    uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!rast || !rgba) {
        free(rgba);
        if (rast) nsvgDeleteRasterizer(rast);
        nsvgDelete(img);
        return 1;
    }

    nsvgRasterize(rast, img, 0.0f, 0.0f, scale, rgba, w, h, w * 4);
    nsvgDeleteRasterizer(rast);
    nsvgDelete(img);

    int rc = emit_rgba(rgba, w, h, cols, rows, force_direct) < 0 ? 1 : 0;
    free(rgba);
    return rc;
}

static int show_webp_fd(int fd, const uint8_t *prefix, size_t prefix_len,
                        int cols, int rows, bool force_direct) {
    size_t len = 0;
    uint8_t *data = read_fd_rest(fd, prefix, prefix_len, &len);
    if (!data || len < 12 || memcmp(data + 8, "WEBP", 4) != 0) {
        free(data);
        fprintf(stderr, "kraph: invalid webp\n");
        return 1;
    }

    int w = 0, h = 0;
    uint8_t *rgba = WebPDecodeRGBA(data, len, &w, &h);
    free(data);
    if (!rgba) {
        fprintf(stderr, "kraph: failed to decode webp\n");
        return 1;
    }

    int rc = emit_rgba(rgba, w, h, cols, rows, force_direct) < 0 ? 1 : 0;
    WebPFree(rgba);
    return rc;
}

struct fd_reader {
    int fd;
    const uint8_t *prefix;
    size_t prefix_len;
    size_t prefix_pos;
    bool eof;
};

static int fd_stbi_read(void *user, char *data, int size) {
    if (size <= 0) return 0;
    struct fd_reader *r = (struct fd_reader *)user;
    int total = 0;
    if (r->prefix_pos < r->prefix_len) {
        size_t avail = r->prefix_len - r->prefix_pos;
        size_t take = (size_t)size < avail ? (size_t)size : avail;
        memcpy(data, r->prefix + r->prefix_pos, take);
        r->prefix_pos += take;
        total += (int)take;
    }
    while (total < size) {
        ssize_t n = read(r->fd, data + total, (size_t)(size - total));
        if (n < 0) {
            if (errno == EINTR) continue;
            r->eof = true;
            break;
        }
        if (n == 0) {
            r->eof = true;
            break;
        }
        total += (int)n;
    }
    return total;
}

static void fd_stbi_skip(void *user, int n) {
    if (n <= 0) return;
    struct fd_reader *r = (struct fd_reader *)user;
    if (r->prefix_pos < r->prefix_len) {
        size_t avail = r->prefix_len - r->prefix_pos;
        size_t take = (size_t)n < avail ? (size_t)n : avail;
        r->prefix_pos += take;
        n -= (int)take;
    }
    char discard[1024];
    while (n > 0) {
        size_t want = (size_t)n < sizeof(discard) ? (size_t)n : sizeof(discard);
        ssize_t got = read(r->fd, discard, want);
        if (got < 0) {
            if (errno == EINTR) continue;
            r->eof = true;
            break;
        }
        if (got == 0) {
            r->eof = true;
            break;
        }
        n -= (int)got;
    }
}

static int fd_stbi_eof(void *user) {
    struct fd_reader *r = (struct fd_reader *)user;
    return r->eof ? 1 : 0;
}

static int show_stream(int fd, int cols, int rows, bool force_direct) {
    uint8_t magic[8];
    ssize_t got = read_up_to(fd, magic, sizeof(magic));
    if (got < 0) {
        fprintf(stderr, "kraph: read error: %s\n", strerror(errno));
        return 1;
    }
    if (got == 0) {
        fprintf(stderr, "kraph: empty input\n");
        return 1;
    }

    if (is_png_magic(magic, (size_t)got)) {
        return stream_png_fd(fd, magic, (size_t)got, cols, rows) < 0 ? 1 : 0;
    }
    if (is_gif_magic(magic, (size_t)got)) {
        return show_gif_fd(fd, magic, (size_t)got, cols, rows, force_direct);
    }
    if (is_ico_magic(magic, (size_t)got)) {
        return show_ico_fd(fd, magic, (size_t)got, cols, rows, force_direct);
    }
    if (is_tiff_magic(magic, (size_t)got)) {
        return show_tiff_fd(fd, magic, (size_t)got, cols, rows, force_direct);
    }
    if (is_svg_magic(magic, (size_t)got)) {
        return show_svg_fd(fd, magic, (size_t)got, cols, rows, force_direct);
    }
    if (is_webp_magic(magic, (size_t)got)) {
        return show_webp_fd(fd, magic, (size_t)got, cols, rows, force_direct);
    }

    struct fd_reader reader = {fd, magic, (size_t)got, 0, false};
    stbi_io_callbacks cb = {fd_stbi_read, fd_stbi_skip, fd_stbi_eof};
    int w = 0, h = 0, comp = 0;
    uint8_t *pixels = stbi_load_from_callbacks(&cb, &reader, &w, &h, &comp, 4);
    if (!pixels) {
        fprintf(stderr, "kraph: unsupported or corrupt image\n");
        return 1;
    }

    int rc = emit_rgba(pixels, w, h, cols, rows, force_direct) < 0 ? 1 : 0;
    stbi_image_free(pixels);
    return rc;
}

static int show_file(const char *path, int cols, int rows, bool force_direct) {
    if (strcmp(path, "-") == 0) {
        return show_stream(STDIN_FILENO, cols, rows, force_direct);
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "kraph: %s: %s\n", path, strerror(errno));
        return 1;
    }

    uint8_t magic[8];
    ssize_t got = read_up_to(fd, magic, sizeof(magic));
    if (got < 0) {
        close(fd);
        fprintf(stderr, "kraph: %s: %s\n", path, strerror(errno));
        return 1;
    }

    if (is_png_magic(magic, (size_t)got)) {
        if (!force_direct && emit_file_png(path, cols, rows) == 0) {
            close(fd);
            return 0;
        }
        int rc = stream_png_fd(fd, magic, (size_t)got, cols, rows) < 0 ? 1 : 0;
        close(fd);
        return rc;
    }
    if (is_gif_magic(magic, (size_t)got)) {
        int rc = show_gif_fd(fd, magic, (size_t)got, cols, rows, force_direct);
        close(fd);
        return rc;
    }
    if (is_ico_magic(magic, (size_t)got)) {
        int rc = show_ico_fd(fd, magic, (size_t)got, cols, rows, force_direct);
        close(fd);
        return rc;
    }
    if (is_tiff_magic(magic, (size_t)got)) {
        int rc = show_tiff_fd(fd, magic, (size_t)got, cols, rows, force_direct);
        close(fd);
        return rc;
    }
    if (is_svg_magic(magic, (size_t)got)) {
        int rc = show_svg_fd(fd, magic, (size_t)got, cols, rows, force_direct);
        close(fd);
        return rc;
    }
    if (is_webp_magic(magic, (size_t)got)) {
        int rc = show_webp_fd(fd, magic, (size_t)got, cols, rows, force_direct);
        close(fd);
        return rc;
    }

    struct fd_reader reader = {fd, magic, (size_t)got, 0, false};
    stbi_io_callbacks cb = {fd_stbi_read, fd_stbi_skip, fd_stbi_eof};
    int w = 0, h = 0, comp = 0;
    uint8_t *pixels = stbi_load_from_callbacks(&cb, &reader, &w, &h, &comp, 4);
    close(fd);
    if (!pixels) {
        fprintf(stderr, "kraph: %s: failed to decode image\n", path);
        return 1;
    }

    int rc = emit_rgba(pixels, w, h, cols, rows, force_direct) < 0 ? 1 : 0;
    stbi_image_free(pixels);
    return rc;
}

static void usage(FILE *out) {
    fprintf(out,
            "Usage: kraph [-c cols] [-r rows] [-v] [-h] [file ...]\n"
            "\n"
            "Display images using the Kitty terminal graphics protocol.\n"
            "Reads from stdin when no files are given (or '-').\n"
            "\n"
            "Options:\n"
            "  -c COLS   Target width in terminal columns\n"
            "  -r ROWS   Target height in terminal rows\n"
            "  -v        Print version\n"
            "  -h        Show this help\n");
}

int main(int argc, char **argv) {
    int cols = 0, rows = 0;
    bool force_direct = should_use_direct();

    int opt;
    while ((opt = getopt(argc, argv, "c:r:vh")) != -1) {
        switch (opt) {
            case 'c':
                if (parse_positive_int(optarg, &cols) < 0) {
                    fprintf(stderr, "kraph: invalid -c value: %s\n", optarg);
                    return 2;
                }
                break;
            case 'r':
                if (parse_positive_int(optarg, &rows) < 0) {
                    fprintf(stderr, "kraph: invalid -r value: %s\n", optarg);
                    return 2;
                }
                break;
            case 'v':
                printf("kraph %s\n", KRAPH_VERSION);
                return 0;
            case 'h':
                usage(stdout);
                return 0;
            default:
                usage(stderr);
                return 2;
        }
    }

    if (optind >= argc && isatty(STDIN_FILENO)) {
        usage(stderr);
        return 2;
    }

    if (isatty(STDOUT_FILENO) && !kitty_graphics_supported()) {
        fprintf(stderr, "kraph: terminal does not support kitty graphics\n");
        return 1;
    }

    if (optind >= argc) {
        return show_stream(STDIN_FILENO, cols, rows, force_direct);
    }

    int status = 0;
    for (int i = optind; i < argc; i++) {
        if (show_file(argv[i], cols, rows, force_direct) != 0) {
            status = 1;
        }
    }
    return status;
}
