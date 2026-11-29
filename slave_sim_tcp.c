/*
 * slave_sim_tcp.c —— 液位 + 姿态传感器从机模拟器(Modbus TCP Server)
 *
 * 模拟 1~8 号从机, 响应上位机(本项目 Qt 程序)的 Modbus TCP 轮询,
 * 用于验证界面实时刷新与 SQLite 数据存储。
 *
 * 寄存器映射(保持寄存器, FC03):
 *   reg0    液位     mm × 10
 *   reg1    状态位   bit0 预警  bit1 报警锁存  bit2 喷淋  bit3 声光  bit4 手动
 *   reg2    倾角 X   ° × 100  (int16, 可为负)
 *   reg3    倾角 Y   ° × 100  (int16, 可为负)
 *   reg4    航向     ° × 10   (0~3599)
 *   reg5    保留
 *   reg100  预警阈值 mm        (FC06 可写)
 *   reg101  报警阈值 mm        (FC06 可写)
 * 线圈(FC05): coil0 手动喷淋, coil1 报警复位
 *
 * 编译(Windows / MinGW):
 *   gcc -O2 -Wall -o slave_sim_tcp.exe slave_sim_tcp.c -lws2_32
 * 编译(Linux):
 *   gcc -O2 -Wall -o slave_sim_tcp slave_sim_tcp.c -lm
 * 运行:
 *   slave_sim_tcp.exe [监听端口, 默认 1502]
 *
 * 上位机操作: 连接方式选 "TCP", IP 127.0.0.1, 端口 1502, 点 "连接"。
 */

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <winsock2.h>
  #include <ws2tcpip.h>
  typedef SOCKET sock_t;
  #define SIM_INVALID_SOCK INVALID_SOCKET
  #define sim_close_sock closesocket
#else
  #include <sys/types.h>
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <errno.h>
  typedef int sock_t;
  #define SIM_INVALID_SOCK (-1)
  #define sim_close_sock close
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <signal.h>
#include <time.h>

#define UNIT_COUNT      8
#define MAX_CLIENTS     16
#define RX_SIZE         2048
#define DEFAULT_PORT    1502

typedef struct {
    double   phase;
    uint16_t warn_mm;
    uint16_t alm_mm;
    int      manual;      /* coil0 手动喷淋 */
    int      latch;       /* 报警锁存, coil1 复位 */
    int      spray;
    int      sounder;
    int      mask;
    double   level_mm;
    double   pitch;
    double   roll;
    double   yaw;
    int      last_warn;
    int      last_latch;
} unit_t;

typedef struct {
    sock_t        fd;
    unsigned char rx[RX_SIZE];
    size_t        rx_len;
} client_t;

static volatile sig_atomic_t g_stop = 0;

static void on_sigint(int sig)
{
    (void)sig;
    g_stop = 1;
}

static double mono_seconds(void)
{
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

static unsigned int be16(const unsigned char *p)
{
    return ((unsigned int)p[0] << 8) | (unsigned int)p[1];
}

static void put16(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)(v & 0xFF);
}

static int send_all(sock_t fd, const unsigned char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int n = send(fd, (const char *)buf + sent, (int)(len - sent), 0);
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

/* ---------------- 模拟数据 ---------------- */
static double surge_for(int index, double tt)
{
    /* 2 号、6 号模拟局部积水上涨, 周期性越过报警阈值 */
    if (index != 1 && index != 5)
        return 0.0;

    double bump = sin(tt * 0.06 + index * 1.3) * 0.9 + 0.1;
    return bump > 0.0 ? 35.0 * bump : 0.0;
}

static void update_unit(unit_t *u, int index, double t)
{
    const double tt = t + u->phase;

    double level = 45.0 + 38.0 * sin(tt * 0.10 + index * 0.7)
                        + 5.0 * sin(tt * 0.9 + index)
                        + surge_for(index, tt);
    if (level < 0.0)
        level = 0.0;

    if (level >= (double)u->alm_mm)
        u->latch = 1;

    u->level_mm = level;
    u->spray    = u->latch || u->manual;
    u->sounder  = u->latch;

    u->pitch = 7.0 * sin(tt * 0.25 + index * 0.6) + 1.2 * sin(tt * 1.7);
    u->roll  = 5.0 * cos(tt * 0.21 + index * 0.4) + 0.9 * sin(tt * 1.3 + index);
    u->yaw   = fmod(tt * 7.0 + index * 45.0, 360.0);
    if (u->yaw < 0.0)
        u->yaw += 360.0;

    const int warn = level >= (double)u->warn_mm;
    u->mask = (warn ? 1 : 0)
            | (u->latch ? 2 : 0)
            | (u->spray ? 4 : 0)
            | (u->sounder ? 8 : 0)
            | (u->manual ? 16 : 0);

    if (warn != u->last_warn || u->latch != u->last_latch) {
        printf("[模拟] %d号 液位 %.1f mm 倾角X %.2f° 倾角Y %.2f° 航向 %.1f°"
               " -> %s%s\n",
               index + 1, u->level_mm, u->pitch, u->roll, u->yaw,
               warn ? "预警 " : "正常 ", u->latch ? "报警锁存" : "");
        fflush(stdout);
        u->last_warn = warn;
        u->last_latch = u->latch;
    }
}

static uint16_t unit_register(const unit_t *u, int reg)
{
    switch (reg) {
    case 0:   return (uint16_t)(int)(u->level_mm * 10.0 + 0.5);
    case 1:   return (uint16_t)u->mask;
    case 2:   return (uint16_t)(int16_t)lround(u->pitch * 100.0);
    case 3:   return (uint16_t)(int16_t)lround(u->roll * 100.0);
    case 4:   return (uint16_t)(int)(u->yaw * 10.0 + 0.5) % 3600;
    case 100: return u->warn_mm;
    case 101: return u->alm_mm;
    default:  return 0;
    }
}

static void sim_write_register(unit_t *u, int index, int reg, unsigned int value)
{
    if (reg == 100) {
        if (value >= 1 && value <= 2000) {
            u->warn_mm = (uint16_t)value;
            printf("[模拟] %d号 预警阈值写入 %u mm\n", index + 1, value);
        }
    } else if (reg == 101) {
        if (value >= 1 && value <= 2000) {
            u->alm_mm = (uint16_t)value;
            printf("[模拟] %d号 报警阈值写入 %u mm\n", index + 1, value);
        }
    } else {
        printf("[模拟] %d号 写入未映射寄存器 %d = %u (已忽略)\n",
               index + 1, reg, value);
    }
    fflush(stdout);
}

static void sim_write_coil(unit_t *u, int index, int coil, int on)
{
    if (coil == 0) {
        u->manual = on;
        printf("[模拟] %d号 手动喷淋 -> %s\n", index + 1, on ? "开" : "关");
    } else if (coil == 1 && on) {
        u->latch = 0;
        printf("[模拟] %d号 报警复位\n", index + 1);
    }
    fflush(stdout);
}

/* ---------------- Modbus TCP 应答 ---------------- */
static void send_exception(const client_t *c, unsigned int tid, int uid,
                           int fc, int code)
{
    unsigned char r[9];
    put16(r, tid);
    r[2] = 0; r[3] = 0;
    put16(r + 4, 3);                 /* uid + fc + code */
    r[6] = (unsigned char)uid;
    r[7] = (unsigned char)(fc | 0x80);
    r[8] = (unsigned char)code;
    send_all(c->fd, r, sizeof(r));
}

static void handle_frame(client_t *c, unit_t *units,
                         const unsigned char *frame, size_t total)
{
    if (total < 8)
        return;

    const unsigned int tid = be16(frame);
    const unsigned int pid = be16(frame + 2);
    const int uid = frame[6];
    const unsigned char *pdu = frame + 7;
    const size_t pdu_len = total - 7;

    if (pid != 0 || uid < 1 || uid > UNIT_COUNT)
        return;

    unit_t *u = &units[uid - 1];
    const int fc = pdu[0];
    unsigned char tx[300];

    if (fc == 0x03 || fc == 0x04) {                 /* 读保持/输入寄存器 */
        if (pdu_len < 5) { send_exception(c, tid, uid, fc, 3); return; }
        const int start = (int)be16(pdu + 1);
        const int qty   = (int)be16(pdu + 3);
        if (qty < 1 || qty > 125) { send_exception(c, tid, uid, fc, 3); return; }

        put16(tx, tid);
        tx[2] = 0; tx[3] = 0;
        put16(tx + 4, (unsigned int)(3 + qty * 2));
        tx[6] = (unsigned char)uid;
        tx[7] = (unsigned char)fc;
        tx[8] = (unsigned char)(qty * 2);
        for (int i = 0; i < qty; ++i)
            put16(tx + 9 + i * 2, unit_register(u, start + i));

        send_all(c->fd, tx, (size_t)(9 + qty * 2));
        return;
    }

    if (fc == 0x05) {                               /* 写单线圈 */
        if (pdu_len < 5) { send_exception(c, tid, uid, fc, 3); return; }
        const int addr = (int)be16(pdu + 1);
        const int val  = (int)be16(pdu + 3);
        sim_write_coil(u, uid - 1, addr, val == 0xFF00);

        put16(tx, tid);
        tx[2] = 0; tx[3] = 0;
        put16(tx + 4, 6);
        tx[6] = (unsigned char)uid;
        memcpy(tx + 7, pdu, 5);                     /* 原样回显 */
        send_all(c->fd, tx, 12);
        return;
    }

    if (fc == 0x06) {                               /* 写单寄存器 */
        if (pdu_len < 5) { send_exception(c, tid, uid, fc, 3); return; }
        const int addr = (int)be16(pdu + 1);
        const unsigned int val = be16(pdu + 3);
        sim_write_register(u, uid - 1, addr, val);

        put16(tx, tid);
        tx[2] = 0; tx[3] = 0;
        put16(tx + 4, 6);
        tx[6] = (unsigned char)uid;
        memcpy(tx + 7, pdu, 5);
        send_all(c->fd, tx, 12);
        return;
    }

    if (fc == 0x0F) {                               /* 写多线圈 */
        if (pdu_len < 6) { send_exception(c, tid, uid, fc, 3); return; }
        const int addr = (int)be16(pdu + 1);
        const int qty  = (int)be16(pdu + 3);
        const int nbytes = pdu[5];
        if (qty < 1 || qty > 1968 || nbytes != (qty + 7) / 8) {
            send_exception(c, tid, uid, fc, 3);
            return;
        }
        for (int i = 0; i < qty; ++i) {
            const int on = (pdu[6 + i / 8] >> (i % 8)) & 1;
            sim_write_coil(u, uid - 1, addr + i, on);
        }
        put16(tx, tid);
        tx[2] = 0; tx[3] = 0;
        put16(tx + 4, 6);
        tx[6] = (unsigned char)uid;
        tx[7] = 0x0F;
        put16(tx + 8, (unsigned int)addr);
        put16(tx + 10, (unsigned int)qty);
        send_all(c->fd, tx, 12);
        return;
    }

    if (fc == 0x10) {                               /* 写多寄存器 */
        if (pdu_len < 6) { send_exception(c, tid, uid, fc, 3); return; }
        const int addr = (int)be16(pdu + 1);
        const int qty  = (int)be16(pdu + 3);
        const int nbytes = pdu[5];
        if (qty < 1 || qty > 123 || nbytes != qty * 2) {
            send_exception(c, tid, uid, fc, 3);
            return;
        }
        for (int i = 0; i < qty; ++i)
            sim_write_register(u, uid - 1, addr + i, be16(pdu + 6 + i * 2));

        put16(tx, tid);
        tx[2] = 0; tx[3] = 0;
        put16(tx + 4, 6);
        tx[6] = (unsigned char)uid;
        tx[7] = 0x10;
        put16(tx + 8, (unsigned int)addr);
        put16(tx + 10, (unsigned int)qty);
        send_all(c->fd, tx, 12);
        return;
    }

    send_exception(c, tid, uid, fc, 1);             /* 非法功能码 */
}

static int client_read(client_t *c, unit_t *units)
{
    int n;
    size_t off = 0;

    if (c->rx_len >= sizeof(c->rx))
        return -1;

    n = recv(c->fd, (char *)c->rx + c->rx_len,
             (int)(sizeof(c->rx) - c->rx_len), 0);
    if (n <= 0)
        return -1;
    c->rx_len += (size_t)n;

    while (c->rx_len - off >= 7) {
        const unsigned int mlen = be16(c->rx + off + 4);
        const size_t total = 6 + (size_t)mlen;
        if (mlen < 2 || total > sizeof(c->rx))
            return -1;
        if (c->rx_len - off < total)
            break;
        handle_frame(c, units, c->rx + off, total);
        off += total;
    }

    if (off > 0) {
        memmove(c->rx, c->rx + off, c->rx_len - off);
        c->rx_len -= off;
    }
    return 0;
}

/* ---------------- 主循环 ---------------- */
int main(int argc, char **argv)
{
    unit_t units[UNIT_COUNT];
    client_t clients[MAX_CLIENTS];
    sock_t listen_fd;
    struct sockaddr_in addr;
    int port = DEFAULT_PORT;
    double last_report = 0.0;

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup 失败\n");
        return 1;
    }
#endif

    if (argc > 1)
        port = atoi(argv[1]);
    if (port <= 0 || port > 65535)
        port = DEFAULT_PORT;

    srand((unsigned)time(NULL));
    for (int i = 0; i < UNIT_COUNT; ++i) {
        memset(&units[i], 0, sizeof(units[i]));
        units[i].phase   = i * 0.9 + (rand() % 100) / 100.0;
        units[i].warn_mm = 20;
        units[i].alm_mm  = 100;
        units[i].last_warn = -1;
        units[i].last_latch = -1;
    }
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        clients[i].fd = SIM_INVALID_SOCK;
        clients[i].rx_len = 0;
    }

    signal(SIGINT, on_sigint);
#ifdef SIGTERM
    signal(SIGTERM, on_sigint);
#endif

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == SIM_INVALID_SOCK) {
        fprintf(stderr, "创建监听 socket 失败\n");
        return 1;
    }

    {
        int reuse = 1;
        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR,
                   (const char *)&reuse, sizeof(reuse));
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "端口 %d 绑定失败(可能被占用)\n", port);
        return 1;
    }
    if (listen(listen_fd, 8) != 0) {
        fprintf(stderr, "listen 失败\n");
        return 1;
    }

    printf("==============================================================\n");
    printf(" 液位 + 姿态传感器从机模拟器 (Modbus TCP Server)\n");
    printf(" 监听: 0.0.0.0:%d   从机地址: 1~8   轮询周期建议 150ms\n", port);
    printf(" 寄存器: 0 液位×10 | 1 状态字 | 2 倾角X×100 | 3 倾角Y×100"
           " | 4 航向×10\n");
    printf(" 上位机: 连接方式 TCP, IP 127.0.0.1, 端口 %d\n", port);
    printf(" 退出: Ctrl+C\n");
    printf("==============================================================\n");
    fflush(stdout);

    while (!g_stop) {
        fd_set rfds;
        struct timeval tv;
        sock_t maxfd = listen_fd;
        int nready;

        FD_ZERO(&rfds);
        FD_SET(listen_fd, &rfds);
        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (clients[i].fd != SIM_INVALID_SOCK) {
                FD_SET(clients[i].fd, &rfds);
                if (clients[i].fd > maxfd)
                    maxfd = clients[i].fd;
            }
        }

        tv.tv_sec = 0;
        tv.tv_usec = 200000;             /* 200ms, 用于刷新模拟数据 */

#ifdef _WIN32
        nready = select(0, &rfds, NULL, NULL, &tv);
#else
        nready = select((int)maxfd + 1, &rfds, NULL, NULL, &tv);
#endif
        if (nready < 0) {
            if (g_stop)
                break;
#ifndef _WIN32
            if (errno == EINTR)
                continue;
#endif
            fprintf(stderr, "select 失败\n");
            break;
        }

        const double t = mono_seconds();
        for (int i = 0; i < UNIT_COUNT; ++i)
            update_unit(&units[i], i, t);

        if (nready > 0 && FD_ISSET(listen_fd, &rfds)) {
            sock_t fd = accept(listen_fd, NULL, NULL);
            if (fd != SIM_INVALID_SOCK) {
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS; ++i) {
                    if (clients[i].fd == SIM_INVALID_SOCK) { slot = i; break; }
                }
                if (slot < 0) {
                    sim_close_sock(fd);
                } else {
                    clients[slot].fd = fd;
                    clients[slot].rx_len = 0;
                    printf("[模拟] 上位机已连接 (fd=%d)\n", (int)fd);
                    fflush(stdout);
                }
            }
        }

        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (clients[i].fd == SIM_INVALID_SOCK)
                continue;
            if (nready > 0 && !FD_ISSET(clients[i].fd, &rfds))
                continue;

            if (client_read(&clients[i], units) != 0) {
                printf("[模拟] 上位机断开 (fd=%d)\n", (int)clients[i].fd);
                fflush(stdout);
                sim_close_sock(clients[i].fd);
                clients[i].fd = SIM_INVALID_SOCK;
                clients[i].rx_len = 0;
            }
        }

        if (t - last_report >= 5.0) {
            last_report = t;
            printf("[模拟] ");
            for (int i = 0; i < UNIT_COUNT; ++i)
                printf("%d号 %.1fmm ", i + 1, units[i].level_mm);
            printf("\n");
            fflush(stdout);
        }
    }

    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].fd != SIM_INVALID_SOCK)
            sim_close_sock(clients[i].fd);
    }
    sim_close_sock(listen_fd);

#ifdef _WIN32
    WSACleanup();
#endif
    printf("\n模拟器已退出\n");
    return 0;
}
