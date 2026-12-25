/*
 * monctrl - switch a DDC/CI monitor between picture-mode presets.
 *
 * The target monitor exposes "Picture mode" as VCP 0x15:
 *   0x0B = Custom
 *   0x30 = Cinema
 *
 * It is not listed in the monitor's capabilities string, so this tool talks
 * the DDC/CI protocol directly over /dev/i2c-N (no ddcutil dependency).
 */

#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <linux/i2c-dev.h>
#include <linux/i2c.h>

#define DDC_ADDR        0x37
#define DDC_DEST        0x6e
#define DDC_SRC         0x51
#define DDC_REPLY_SEED  0x50

#define DDC_OP_GET_VCP  0x01
#define DDC_OP_GET_REPLY 0x02
#define DDC_OP_SET_VCP  0x03

#define VCP_PICTURE_MODE 0x15
#define MODE_CUSTOM      0x000b
#define MODE_CINEMA      0x0030

#define DDC_DELAY_US    50000
#define DDC_RETRY_DELAY_US 40000

typedef struct {
    int fd;
    int bus;
    char connector[64];
} monitor_t;

static void sleep_us(unsigned int usec)
{
    struct timespec ts;
    ts.tv_sec = usec / 1000000;
    ts.tv_nsec = (long)(usec % 1000000) * 1000L;
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

static uint8_t ddc_checksum(uint8_t seed, const uint8_t *buf, size_t len)
{
    uint8_t ck = seed;
    for (size_t i = 0; i < len; i++)
        ck ^= buf[i];
    return ck;
}

static int i2c_write_bytes(int fd, const uint8_t *buf, size_t len)
{
    struct i2c_msg msg = {
        .addr  = DDC_ADDR,
        .flags = 0,
        .len   = (uint16_t)len,
        .buf   = (uint8_t *)buf,
    };
    struct i2c_rdwr_ioctl_data xfer = {
        .msgs   = &msg,
        .nmsgs  = 1,
    };
    return ioctl(fd, I2C_RDWR, &xfer) == 1 ? 0 : -1;
}

static int i2c_read_bytes(int fd, uint8_t *buf, size_t len)
{
    struct i2c_msg msg = {
        .addr  = DDC_ADDR,
        .flags = I2C_M_RD,
        .len   = (uint16_t)len,
        .buf   = buf,
    };
    struct i2c_rdwr_ioctl_data xfer = {
        .msgs   = &msg,
        .nmsgs  = 1,
    };
    return ioctl(fd, I2C_RDWR, &xfer) == 1 ? 0 : -1;
}

/*
 * Read a VCP feature.  Returns 0 on success, -1 on communication failure,
 * -2 if the monitor explicitly reports the feature as unsupported.
 */
static int ddc_get_vcp(int fd, uint8_t vcp, uint16_t *cur, uint16_t *max)
{
    const int attempts = 8;

    for (int attempt = 0; attempt < attempts; attempt++) {
        uint8_t req[5];
        req[0] = DDC_SRC;
        req[1] = 0x80 | 2;          /* 2 following bytes: opcode + VCP code */
        req[2] = DDC_OP_GET_VCP;
        req[3] = vcp;
        req[4] = ddc_checksum(DDC_DEST, req, 4);

        if (i2c_write_bytes(fd, req, sizeof(req)) < 0) {
            sleep_us(DDC_RETRY_DELAY_US);
            continue;
        }

        sleep_us(DDC_DELAY_US);

        uint8_t buf[12];
        memset(buf, 0, sizeof(buf));
        if (i2c_read_bytes(fd, buf, sizeof(buf)) < 0) {
            sleep_us(DDC_RETRY_DELAY_US);
            continue;
        }

        /* A few adapters prepend a pad byte; find the reply frame header. */
        int off = -1;
        for (int i = 0; i < 2; i++) {
            if (buf[i] == DDC_DEST && (buf[i + 1] & 0x80)) {
                off = i;
                break;
            }
        }
        if (off < 0)
            continue;

        /* 0x80 with no payload is the DDC/CI "null message": display busy. */
        if (buf[off + 1] == 0x80) {
            sleep_us(DDC_RETRY_DELAY_US);
            continue;
        }

        if ((buf[off + 1] & 0x7f) != 8)
            continue;
        if (buf[off + 2] != DDC_OP_GET_REPLY)
            continue;
        if (buf[off + 4] != vcp)
            continue;
        if (buf[off + 3] == 0x01)
            return -2;
        if (buf[off + 3] != 0x00)
            continue;

        uint8_t expected = ddc_checksum(DDC_REPLY_SEED, buf + off, 10);
        if (buf[off + 10] != expected)
            continue;

        uint16_t max_val = ((uint16_t)buf[off + 6] << 8) | buf[off + 7];
        uint16_t cur_val = ((uint16_t)buf[off + 8] << 8) | buf[off + 9];

        if (cur_val > max_val)
            cur_val = max_val;

        if (cur)
            *cur = cur_val;
        if (max)
            *max = max_val;
        return 0;
    }

    return -1;
}

/* Write a VCP feature and verify it by reading it back. */
static int ddc_set_vcp(int fd, uint8_t vcp, uint16_t value)
{
    const int attempts = 4;

    for (int attempt = 0; attempt < attempts; attempt++) {
        uint8_t req[7];
        req[0] = DDC_SRC;
        req[1] = 0x80 | 4;          /* 4 following bytes: opcode + VCP + value */
        req[2] = DDC_OP_SET_VCP;
        req[3] = vcp;
        req[4] = (uint8_t)(value >> 8);
        req[5] = (uint8_t)(value & 0xff);
        req[6] = ddc_checksum(DDC_DEST, req, 6);

        if (i2c_write_bytes(fd, req, sizeof(req)) < 0) {
            sleep_us(DDC_RETRY_DELAY_US);
            continue;
        }

        sleep_us(DDC_DELAY_US);

        uint16_t cur = 0;
        if (ddc_get_vcp(fd, vcp, &cur, NULL) == 0 && cur == value)
            return 0;

        sleep_us(DDC_RETRY_DELAY_US);
    }

    return -1;
}

static int read_status_file(const char *path, char *buf, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (!fgets(buf, (int)size, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

static bool is_internal_connector(const char *name)
{
    return strstr(name, "eDP") || strstr(name, "LVDS") || strstr(name, "DSI");
}

/*
 * Find a connected, enabled display whose DDC bus answers a Get VCP for
 * picture mode.  Returns 0 and fills m on success.
 */
static int find_monitor(monitor_t *m, bool verbose)
{
    DIR *dir = opendir("/sys/class/drm");
    if (!dir) {
        fprintf(stderr, "monctrl: cannot open /sys/class/drm: %s\n", strerror(errno));
        return -1;
    }

    bool permission_denied = false;
    struct dirent *de;

    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "card", 4) != 0 || !strchr(de->d_name, '-'))
            continue;
        if (is_internal_connector(de->d_name))
            continue;

        char path[PATH_MAX];
        char status[64];

        snprintf(path, sizeof(path), "/sys/class/drm/%s/status", de->d_name);
        if (read_status_file(path, status, sizeof(status)) < 0)
            continue;
        if (strcmp(status, "connected") != 0)
            continue;

        snprintf(path, sizeof(path), "/sys/class/drm/%s/enabled", de->d_name);
        if (read_status_file(path, status, sizeof(status)) == 0 &&
            strcmp(status, "disabled") == 0)
            continue;

        char resolved[PATH_MAX];
        snprintf(path, sizeof(path), "/sys/class/drm/%s/ddc", de->d_name);
        if (!realpath(path, resolved))
            continue;

        const char *base = strrchr(resolved, '/');
        base = base ? base + 1 : resolved;
        if (strncmp(base, "i2c-", 4) != 0)
            continue;

        char *endptr = NULL;
        long bus = strtol(base + 4, &endptr, 10);
        if (endptr == base + 4 || *endptr != '\0' || bus < 0 || bus > 999)
            continue;

        char devpath[64];
        snprintf(devpath, sizeof(devpath), "/dev/i2c-%ld", bus);
        int fd = open(devpath, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            if (errno == EACCES || errno == EPERM)
                permission_denied = true;
            if (verbose)
                fprintf(stderr, "monctrl: cannot open %s: %s\n", devpath, strerror(errno));
            continue;
        }

        uint16_t cur = 0, max = 0;
        int rc = ddc_get_vcp(fd, VCP_PICTURE_MODE, &cur, &max);
        if (rc == 0) {
            m->fd = fd;
            m->bus = (int)bus;
            snprintf(m->connector, sizeof(m->connector), "%.*s",
                     (int)sizeof(m->connector) - 1, de->d_name);
            closedir(dir);
            if (verbose)
                fprintf(stderr, "monctrl: using %s (%s), picture mode = 0x%02x\n",
                        devpath, m->connector, cur);
            return 0;
        }

        if (verbose)
            fprintf(stderr, "monctrl: %s (%s) did not answer VCP 0x%02x (rc=%d)\n",
                    devpath, de->d_name, VCP_PICTURE_MODE, rc);
        close(fd);
    }

    closedir(dir);

    if (permission_denied) {
        fprintf(stderr,
                "monctrl: permission denied on /dev/i2c-*; install the udev rule "
                "(see udev/60-monctrl-i2c.rules) or run as a user with I2C access\n");
    } else {
        fprintf(stderr, "monctrl: no DDC/CI monitor supporting VCP 0x%02x found\n",
                VCP_PICTURE_MODE);
    }
    return -1;
}

static int open_bus(monitor_t *m, int bus)
{
    char devpath[64];
    snprintf(devpath, sizeof(devpath), "/dev/i2c-%d", bus);

    int fd = open(devpath, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "monctrl: cannot open %s: %s\n", devpath, strerror(errno));
        return -1;
    }

    m->fd = fd;
    m->bus = bus;
    snprintf(m->connector, sizeof(m->connector), "bus %d", bus);
    return 0;
}

static const char *mode_name(uint16_t value)
{
    switch (value) {
    case MODE_CUSTOM:
        return "custom";
    case MODE_CINEMA:
        return "cinema";
    default:
        return "unknown";
    }
}

static int parse_mode(const char *s, uint16_t *value)
{
    if (strcasecmp(s, "custom") == 0) {
        *value = MODE_CUSTOM;
        return 0;
    }
    if (strcasecmp(s, "cinema") == 0) {
        *value = MODE_CINEMA;
        return 0;
    }

    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 0);
    if (errno == 0 && end != s && *end == '\0' && v <= 0xffff) {
        *value = (uint16_t)v;
        return 0;
    }
    return -1;
}

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: monctrl [--bus N] [--verbose] <command>\n"
            "\n"
            "Commands:\n"
            "  get                Print the current picture mode (custom, cinema, unknown)\n"
            "  set <mode>         Set picture mode: custom | cinema | 0xNNNN\n"
            "  toggle             Switch custom <-> cinema (any other mode -> cinema)\n"
            "\n"
            "Options:\n"
            "  --bus N            Use /dev/i2c-N instead of auto-detecting the monitor\n"
            "  -v, --verbose      Print diagnostics to stderr\n"
            "  -h, --help         Show this help\n"
            "\n"
            "Environment:\n"
            "  MONCTRL_BUS        Same as --bus (overridden by --bus)\n");
}

static int parse_int(const char *s, int *out)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 0 || v > 999)
        return -1;
    *out = (int)v;
    return 0;
}

int main(int argc, char **argv)
{
    int bus = -1;
    bool verbose = false;

    const char *env_bus = getenv("MONCTRL_BUS");
    if (env_bus && *env_bus) {
        if (parse_int(env_bus, &bus) < 0) {
            fprintf(stderr, "monctrl: invalid MONCTRL_BUS value: %s\n", env_bus);
            return 2;
        }
    }

    int argi = 1;
    while (argi < argc && argv[argi][0] == '-') {
        if (strcmp(argv[argi], "--") == 0) {
            argi++;
            break;
        } else if (strcmp(argv[argi], "-h") == 0 || strcmp(argv[argi], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[argi], "-v") == 0 || strcmp(argv[argi], "--verbose") == 0) {
            verbose = true;
            argi++;
        } else if (strcmp(argv[argi], "--bus") == 0) {
            if (argi + 1 >= argc || parse_int(argv[argi + 1], &bus) < 0) {
                fprintf(stderr, "monctrl: --bus requires a bus number (0-999)\n");
                return 2;
            }
            argi += 2;
        } else if (strncmp(argv[argi], "--bus=", 6) == 0) {
            if (parse_int(argv[argi] + 6, &bus) < 0) {
                fprintf(stderr, "monctrl: invalid --bus value: %s\n", argv[argi] + 6);
                return 2;
            }
            argi++;
        } else {
            fprintf(stderr, "monctrl: unknown option: %s\n", argv[argi]);
            usage(stderr);
            return 2;
        }
    }

    if (argi >= argc) {
        usage(stderr);
        return 2;
    }

    const char *cmd = argv[argi++];
    const char *arg = (argi < argc) ? argv[argi] : NULL;

    uint16_t target = 0;
    if (strcmp(cmd, "get") == 0) {
        if (arg) {
            fprintf(stderr, "monctrl: 'get' takes no arguments\n");
            return 2;
        }
    } else if (strcmp(cmd, "set") == 0) {
        if (!arg || parse_mode(arg, &target) < 0) {
            fprintf(stderr, "monctrl: 'set' requires custom, cinema, or a numeric value\n");
            return 2;
        }
        if (argi + 1 < argc) {
            fprintf(stderr, "monctrl: too many arguments\n");
            return 2;
        }
    } else if (strcmp(cmd, "toggle") == 0) {
        if (arg) {
            fprintf(stderr, "monctrl: 'toggle' takes no arguments\n");
            return 2;
        }
    } else {
        fprintf(stderr, "monctrl: unknown command: %s\n", cmd);
        usage(stderr);
        return 2;
    }

    monitor_t mon;
    memset(&mon, 0, sizeof(mon));
    mon.fd = -1;

    if (bus >= 0) {
        if (open_bus(&mon, bus) < 0)
            return 3;
    } else if (find_monitor(&mon, verbose) < 0) {
        return 3;
    }

    int rc = 0;
    uint16_t cur = 0;

    if (strcmp(cmd, "get") == 0) {
        int grc = ddc_get_vcp(mon.fd, VCP_PICTURE_MODE, &cur, NULL);
        if (grc < 0) {
            fprintf(stderr, "monctrl: failed to read picture mode (VCP 0x%02x)%s\n",
                    VCP_PICTURE_MODE, grc == -2 ? ": unsupported by monitor" : "");
            rc = 4;
        } else {
            printf("%s\n", mode_name(cur));
            if (cur != MODE_CUSTOM && cur != MODE_CINEMA)
                fprintf(stderr, "monctrl: monitor reports unknown picture mode 0x%04x\n", cur);
        }
    } else if (strcmp(cmd, "toggle") == 0) {
        int grc = ddc_get_vcp(mon.fd, VCP_PICTURE_MODE, &cur, NULL);
        if (grc < 0) {
            fprintf(stderr, "monctrl: failed to read picture mode (VCP 0x%02x)%s\n",
                    VCP_PICTURE_MODE, grc == -2 ? ": unsupported by monitor" : "");
            rc = 4;
        } else {
            target = (cur == MODE_CINEMA) ? MODE_CUSTOM : MODE_CINEMA;
            if (ddc_set_vcp(mon.fd, VCP_PICTURE_MODE, target) < 0) {
                fprintf(stderr, "monctrl: failed to set picture mode to 0x%04x\n", target);
                rc = 4;
            } else {
                printf("%s\n", mode_name(target));
            }
        }
    } else { /* set */
        if (ddc_set_vcp(mon.fd, VCP_PICTURE_MODE, target) < 0) {
            fprintf(stderr, "monctrl: failed to set picture mode to 0x%04x\n", target);
            rc = 4;
        } else {
            printf("%s\n", mode_name(target));
        }
    }

    close(mon.fd);
    return rc;
}
