/* 查询 UVC 设备能力并独立验证 V4L2 MMAP 采集。 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <time.h>
#include <unistd.h>
#include <linux/videodev2.h>

#define CAM_PROBE_DEVS   16
#define CAM_PROBE_BUFS   4

static int xioctl(int fd, unsigned long req, void * arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r < 0 && errno == EINTR);
    return r;
}

static void fourcc_str(uint32_t f, char out[5])
{
    out[0] = (char)(f & 0xFF);
    out[1] = (char)((f >> 8) & 0xFF);
    out[2] = (char)((f >> 16) & 0xFF);
    out[3] = (char)((f >> 24) & 0xFF);
    for (int i = 0; i < 4; i++)
        if (out[i] < 32 || out[i] > 126) out[i] = '.';
    out[4] = '\0';
}

static uint32_t parse_fourcc(const char * s)
{
    if (s == NULL || strlen(s) != 4) return 0;
    return (uint32_t)(unsigned char)s[0]
         | ((uint32_t)(unsigned char)s[1] << 8)
         | ((uint32_t)(unsigned char)s[2] << 16)
         | ((uint32_t)(unsigned char)s[3] << 24);
}

static bool is_capture_dev(const struct v4l2_capability * cap)
{
    uint32_t caps = (cap->capabilities & V4L2_CAP_DEVICE_CAPS)
                  ? cap->device_caps : cap->capabilities;
    return (caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING);
}

static int open_dev(const char * want, char * path_out, size_t path_cap)
{
    if (want != NULL && *want) {
        snprintf(path_out, path_cap, "%s", want);
        return open(path_out, O_RDWR | O_NONBLOCK);
    }
    for (int i = 0; i < CAM_PROBE_DEVS; i++) {
        char p[64];
        struct v4l2_capability cap;
        snprintf(p, sizeof(p), "/dev/video%d", i);
        int fd = open(p, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        int  qr = xioctl(fd, VIDIOC_QUERYCAP, &cap);
        bool ok = (qr == 0) && is_capture_dev(&cap);
        if (!ok) {
            printf("  [跳过] %s（%s）\n", p, qr < 0 ? "QUERYCAP 失败" : "非采集设备");
            close(fd);
            continue;
        }
        snprintf(path_out, path_cap, "%s", p);
        return fd;
    }
    path_out[0] = '\0';
    return -1;
}

static void print_caps(const char * path, const struct v4l2_capability * cap)
{
    printf("设备节点        : %s\n", path);
    printf("驱动            : %s\n", cap->driver);
    printf("板卡            : %s\n", cap->card);
    printf("总线            : %s\n", cap->bus_info);
    printf("驱动版本        : %u.%u.%u\n",
           (cap->version >> 16) & 0xFF, (cap->version >> 8) & 0xFF, cap->version & 0xFF);

    uint32_t caps = (cap->capabilities & V4L2_CAP_DEVICE_CAPS)
                  ? cap->device_caps : cap->capabilities;
    printf("能力位          : 0x%08x（%s）\n", caps,
           (cap->capabilities & V4L2_CAP_DEVICE_CAPS) ? "取自 device_caps" : "取自 capabilities");
    printf("    %s VIDEO_CAPTURE  可采集\n",   (caps & V4L2_CAP_VIDEO_CAPTURE)  ? "[有]" : "[无]");
    printf("    %s STREAMING      支持流式\n", (caps & V4L2_CAP_STREAMING)      ? "[有]" : "[无]");
    printf("    %s EXT_PIX_FORMAT 扩展格式\n", (caps & V4L2_CAP_EXT_PIX_FORMAT) ? "[有]" : "[无]");
    printf("    %s READWRITE      read/write 方式\n", (caps & V4L2_CAP_READWRITE) ? "[有]" : "[无]");
    printf("    %s ASYNCIO        异步 IO\n",  (caps & V4L2_CAP_ASYNCIO)        ? "[有]" : "[无]");
}

static void print_interval(const struct v4l2_fract * iv)
{
    if (iv->numerator == 0) {
        printf("间隔非法(分子为0)");
        return;
    }
    printf("%.3f fps", (double)iv->denominator / (double)iv->numerator);
}

static void list_formats(int fd)
{
    printf("\n支持的采集格式（VIDIOC_ENUM_FMT 逐项枚举）：\n");
    struct v4l2_fmtdesc fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int nfmt = 0;
    while (xioctl(fd, VIDIOC_ENUM_FMT, &fmt) == 0) {
        char f[5];
        fourcc_str(fmt.pixelformat, f);
        printf("  [%d] '%s' %s%s\n", nfmt, f, fmt.description,
               (fmt.flags & V4L2_FMT_FLAG_COMPRESSED) ? "（压缩格式，需软解）" : "");
        nfmt++;

        struct v4l2_frmsizeenum fs;
        memset(&fs, 0, sizeof(fs));
        fs.pixel_format = fmt.pixelformat;
        fs.index = 0;
        while (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0) {
            if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                printf("      尺寸 %ux%u\n", fs.discrete.width, fs.discrete.height);
                struct v4l2_frmivalenum fi;
                memset(&fi, 0, sizeof(fi));
                fi.pixel_format = fmt.pixelformat;
                fi.width = fs.discrete.width;
                fi.height = fs.discrete.height;
                fi.index = 0;
                while (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) == 0) {
                    printf("        帧率 ");
                    if (fi.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
                        print_interval(&fi.discrete);
                    } else if (fi.type == V4L2_FRMIVAL_TYPE_STEPWISE) {
                        printf("stepwise %.3f ~ %.3f fps",
                               (double)fi.stepwise.max.denominator / (double)fi.stepwise.max.numerator,
                               (double)fi.stepwise.min.denominator / (double)fi.stepwise.min.numerator);
                    } else {
                        printf("continuous（任意）");
                    }
                    printf("\n");
                    fi.index++;
                }
            } else if (fs.type == V4L2_FRMSIZE_TYPE_STEPWISE) {
                printf("      尺寸 stepwise %ux%u ~ %ux%u（步进 %ux%u）\n",
                       fs.stepwise.min_width, fs.stepwise.min_height,
                       fs.stepwise.max_width, fs.stepwise.max_height,
                       fs.stepwise.step_width, fs.stepwise.step_height);
            } else {
                /* v4l2_frmsizeenum 只有 discrete / stepwise 两种形态
                 * （continuous 是 v4l2_frmivalenum 独有的），此处仅作兜底。 */
                printf("      尺寸 其它类型(type=%u)\n", fs.type);
            }
            fs.index++;
        }
        fmt.index++;
    }
    if (nfmt == 0) printf("  （驱动未报告任何采集格式）\n");
}

static int64_t monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int save_frame(const char *path, const void *data, size_t size)
{
    FILE *out = fopen(path, "wb");
    if (!out) return -1;
    bool written = fwrite(data, 1, size, out) == size;
    return fclose(out) == 0 && written ? 0 : -1;
}

static int bench(int fd, uint32_t fourcc, uint16_t w, uint16_t h,
                 int want, int seconds, const char *sample)
{
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    struct v4l2_format fmt = { .type = type };
    fmt.fmt.pix.width = w;
    fmt.fmt.pix.height = h;
    fmt.fmt.pix.pixelformat = fourcc;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd, VIDIOC_S_FMT, &fmt) < 0) {
        perror("VIDIOC_S_FMT");
        return -1;
    }

    char format[5];
    fourcc_str(fmt.fmt.pix.pixelformat, format);
    printf("format=%s width=%u height=%u\n",
           format, fmt.fmt.pix.width, fmt.fmt.pix.height);
    if (sample && fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG) {
        fprintf(stderr, "-o 需要摄像头协商出 MJPG 格式\n");
        return -1;
    }

    struct v4l2_requestbuffers req = {
        .count = CAM_PROBE_BUFS, .type = type, .memory = V4L2_MEMORY_MMAP
    };
    if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count == 0) {
        fprintf(stderr, "VIDIOC_REQBUFS: 未获得缓冲区\n");
        return -1;
    }

    void *starts[CAM_PROBE_BUFS] = {0};
    size_t lengths[CAM_PROBE_BUFS] = {0};
    unsigned count = req.count < CAM_PROBE_BUFS ? req.count : CAM_PROBE_BUFS;
    unsigned mapped = 0;
    unsigned frames = 0;
    unsigned errors = 0;
    bool saved = false;
    bool streaming = false;
    int64_t started = 0;
    int result = -1;

    for (unsigned i = 0; i < count; i++) {
        struct v4l2_buffer buffer = {
            .type = type, .memory = V4L2_MEMORY_MMAP, .index = i
        };
        if (xioctl(fd, VIDIOC_QUERYBUF, &buffer) < 0) {
            perror("VIDIOC_QUERYBUF");
            goto cleanup;
        }
        starts[i] = mmap(NULL, buffer.length, PROT_READ | PROT_WRITE,
                         MAP_SHARED, fd, buffer.m.offset);
        if (starts[i] == MAP_FAILED) {
            perror("mmap");
            goto cleanup;
        }
        lengths[i] = buffer.length;
        mapped++;
        if (xioctl(fd, VIDIOC_QBUF, &buffer) < 0) {
            perror("VIDIOC_QBUF");
            goto cleanup;
        }
    }

    if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
        perror("VIDIOC_STREAMON");
        goto cleanup;
    }
    streaming = true;
    started = monotonic_ms();
    const int64_t deadline = started + (int64_t)seconds * 1000;
    for (;;) {
        if (!seconds && frames + errors >= (unsigned)want) break;
        int timeout = 2000;
        if (seconds) {
            int64_t remaining = deadline - monotonic_ms();
            if (remaining <= 0) break;
            if (remaining < timeout) timeout = (int)remaining;
        }

        struct pollfd poll_fd = { .fd = fd, .events = POLLIN };
        int ready = poll(&poll_fd, 1, timeout);
        if (ready < 0 && errno == EINTR) continue;
        if (ready == 0 && seconds && monotonic_ms() >= deadline) break;
        if (ready <= 0 || poll_fd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "采集设备超时或断开\n");
            goto cleanup;
        }

        struct v4l2_buffer buffer = { .type = type, .memory = V4L2_MEMORY_MMAP };
        if (xioctl(fd, VIDIOC_DQBUF, &buffer) < 0) {
            if (errno == EAGAIN) continue;
            perror("VIDIOC_DQBUF");
            goto cleanup;
        }
        if (buffer.index >= mapped) {
            fprintf(stderr, "驱动返回了未映射的缓冲区编号\n");
            goto cleanup;
        }

        /* DQBUF 后应用拥有该缓冲区，QBUF 后由驱动复用。 */
        if ((buffer.flags & V4L2_BUF_FLAG_ERROR) ||
            buffer.bytesused == 0 || buffer.bytesused > lengths[buffer.index]) {
            errors++;
        } else {
            if (sample && !saved) {
                if (save_frame(sample, starts[buffer.index], buffer.bytesused) != 0) {
                    perror(sample);
                    goto cleanup;
                }
                saved = true;
            }
            frames++;
        }
        if (xioctl(fd, VIDIOC_QBUF, &buffer) < 0) {
            perror("VIDIOC_QBUF");
            goto cleanup;
        }
    }
    if (frames > 0 && (!sample || saved)) result = 0;

cleanup:
    if (streaming && xioctl(fd, VIDIOC_STREAMOFF, &type) < 0) {
        perror("VIDIOC_STREAMOFF");
        result = -1;
    }
    for (unsigned i = 0; i < mapped; i++) munmap(starts[i], lengths[i]);
    if (started)
        printf("frames=%u errors=%u elapsed_ms=%lld\n",
               frames, errors, (long long)(monotonic_ms() - started));
    return result;
}

int main(int argc, char ** argv)
{
    const char * dev = NULL;
    uint32_t fourcc = V4L2_PIX_FMT_MJPEG;
    uint16_t w = 320, h = 240;
    int want = 30;
    int seconds = 0;
    const char *sample = NULL;
    bool do_bench = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            dev = argv[++i];
        } else if (!strcmp(argv[i], "-f") && i + 1 < argc) {
            fourcc = parse_fourcc(argv[++i]);
            if (fourcc == 0) {
                fprintf(stderr, "错误：-f 需要 4 字符格式码，如 MJPG / YUYV\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "-w") && i + 1 < argc) {
            w = (uint16_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-h") && i + 1 < argc) {
            h = (uint16_t)atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            want = atoi(argv[++i]);
            if (want < 1) want = 1;
        } else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
            char *end;
            long value = strtol(argv[++i], &end, 10);
            if (*end != '\0' || value < 1 || value > 3600) return 2;
            seconds = (int)value;
            do_bench = true;
        } else if (!strcmp(argv[i], "-o") && i + 1 < argc) {
            sample = argv[++i];
            do_bench = true;
        } else if (!strcmp(argv[i], "-b")) {
            do_bench = true;
        } else if (!strcmp(argv[i], "--help")) {
            printf("用法: %s [-d /dev/videoN] [-b] [-f MJPG] [-w 320] [-h 240] [-n 30] [-s 30] [-o frame.jpg]\n", argv[0]);
            printf("  -d  指定设备节点（缺省扫 /dev/video0..15）\n");
            printf("  -b  列完能力后实测帧率\n");
            printf("  -f  像素格式四字符码（缺省 MJPG）\n");
            printf("  -w/-h  请求分辨率（缺省 320x240）  -n  实测取帧数（缺省 30）\n");
            printf("  -s  采集秒数，覆盖 -n  -o  保存第一个有效 MJPG 帧\n");
            return 0;
        } else {
            fprintf(stderr, "未知参数：%s（--help 看用法）\n", argv[i]);
            return 2;
        }
    }

    char path[64];
    int fd = open_dev(dev, path, sizeof(path));
    if (fd < 0) {
        fprintf(stderr, "找不到可用的采集设备（可试 -d /dev/videoN）\n");
        return 1;
    }

    struct v4l2_capability cap;
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0) {
        fprintf(stderr, "QUERYCAP 失败: %s\n", strerror(errno));
        close(fd);
        return 1;
    }
    printf("===== 摄像头能力清单（cam_probe）=====\n");
    print_caps(path, &cap);
    list_formats(fd);

    int result = do_bench ? bench(fd, fourcc, w, h, want, seconds, sample) : 0;
    close(fd);
    return result == 0 ? 0 : 1;
}
