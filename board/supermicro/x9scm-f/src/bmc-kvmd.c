/*
 * bmc-kvmd: Lightweight RFB 3.8 + RFC 6455 WebSocket KVM daemon for new-bmc
 * Captures frames from /dev/vcd0 (WPCM450 VCD + GFXI) and forwards USB HID
 * keyboard/absolute mouse input to /dev/hidg0 and /dev/hidg1.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KVM_PORT        5901
#define MAX_KVM_CLIENTS 3
#define VCD_DEV         "/dev/vcd0"
#define HID_KBD_DEV     "/dev/hidg0"
#define HID_MSE_DEV     "/dev/hidg1"
#define STANDBY_W       640U
#define STANDBY_H       360U
#define MAX_W           1280U
#define MAX_H           1024U
#define TILE_SZ         32U
#define RFB_ENC_RAW     0
#define RFB_ENC_RLE555  (-260)
#define RFB_ENC_DESK_SZ (-223)

struct wpcm450_vcd_info {
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t bpp;
	uint32_t fb_size;
	uint32_t dispst;
	uint32_t pdid;
	uint32_t signal_ok;
	uint32_t irq_count;
};

struct wpcm450_vcd_cap {
	uint32_t compare;
	uint32_t status;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t reserved;
};

#define VCD_DIFF_SIZE   512U
#define VCD_IOC_GET_INFO _IOR('V', 1, struct wpcm450_vcd_info)
#define VCD_IOC_CAPTURE  _IOWR('V', 2, struct wpcm450_vcd_cap)
#define VCD_IOC_GET_DIFF _IOR('V', 3, struct wpcm450_vcd_diff)

struct wpcm450_vcd_diff {
	uint8_t bytes[VCD_DIFF_SIZE];
};

static volatile sig_atomic_t running = 1;
static uint16_t standby_rgb565[STANDBY_W * STANDBY_H];
static uint16_t standby_rgb555[STANDBY_W * STANDBY_H];

static void on_sig(int sig)
{
	(void)sig;
	running = 0;
}

/* --- Compact SHA-1 + Base64 for RFC 6455 WebSocket handshake --- */
static uint32_t rol32(uint32_t v, int n)
{
	return (v << n) | (v >> (32 - n));
}

static void sha1_digest(const uint8_t *data, size_t len, uint8_t out[20])
{
	uint32_t h[5] = {
		0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U
	};
	size_t padded = ((len + 8) / 64 + 1) * 64;
	uint8_t *buf = calloc(1, padded);
	if (!buf)
		return;
	memcpy(buf, data, len);
	buf[len] = 0x80;
	uint64_t bitlen = (uint64_t)len * 8ULL;
	for (int i = 0; i < 8; i++)
		buf[padded - 1 - i] = (uint8_t)(bitlen >> (i * 8));

	for (size_t off = 0; off < padded; off += 64) {
		uint32_t w[80];
		for (int i = 0; i < 16; i++) {
			w[i] = ((uint32_t)buf[off + i * 4] << 24) |
			       ((uint32_t)buf[off + i * 4 + 1] << 16) |
			       ((uint32_t)buf[off + i * 4 + 2] << 8) |
			       (uint32_t)buf[off + i * 4 + 3];
		}
		for (int i = 16; i < 80; i++)
			w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int i = 0; i < 80; i++) {
			uint32_t f, k;
			if (i < 20) {
				f = (b & c) | ((~b) & d);
				k = 0x5A827999U;
			} else if (i < 40) {
				f = b ^ c ^ d;
				k = 0x6ED9EBA1U;
			} else if (i < 60) {
				f = (b & c) | (b & d) | (c & d);
				k = 0x8F1BBCDCU;
			} else {
				f = b ^ c ^ d;
				k = 0xCA62C1D6U;
			}
			uint32_t t = rol32(a, 5) + f + e + k + w[i];
			e = d;
			d = c;
			c = rol32(b, 30);
			b = a;
			a = t;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
	}
	free(buf);
	for (int i = 0; i < 5; i++) {
		out[i * 4] = (uint8_t)(h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)h[i];
	}
}

static void b64_encode(const uint8_t *in, size_t len, char *out)
{
	static const char tbl[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i = 0, o = 0;
	while (i < len) {
		uint32_t a = in[i++];
		uint32_t b = (i < len) ? in[i++] : 0;
		uint32_t c = (i < len) ? in[i++] : 0;
		uint32_t triple = (a << 16) | (b << 8) | c;
		out[o++] = tbl[(triple >> 18) & 0x3f];
		out[o++] = tbl[(triple >> 12) & 0x3f];
		out[o++] = tbl[(triple >> 6) & 0x3f];
		out[o++] = tbl[triple & 0x3f];
	}
	if (len % 3 == 1) {
		out[o - 1] = '=';
		out[o - 2] = '=';
	} else if (len % 3 == 2) {
		out[o - 1] = '=';
	}
	out[o] = '\0';
}

/* --- Transport abstraction (raw TCP or RFC 6455 WebSocket binary stream) --- */
struct kvm_conn {
	int fd;
	bool is_ws;
	pthread_mutex_t *tx_mu;
	uint8_t ws_buf[8192];
	size_t ws_off;
	size_t ws_len;
};

static int tcp_read_exact(int fd, uint8_t *buf, size_t len)
{
	size_t got = 0;
	while (got < len) {
		ssize_t r = recv(fd, buf + got, len - got, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		got += (size_t)r;
	}
	return 0;
}

static int tcp_write_all(int fd, const uint8_t *buf, size_t len)
{
	size_t sent = 0;
	while (sent < len) {
		ssize_t w = send(fd, buf + sent, len - sent, 0);
		if (w <= 0) {
			if (w < 0 && errno == EINTR)
				continue;
			return -1;
		}
		sent += (size_t)w;
	}
	return 0;
}

static int ws_send_frame(int fd, uint8_t opcode, const uint8_t *data, size_t len)
{
	uint8_t hdr[10];
	size_t hlen = 0;
	hdr[0] = 0x80 | (opcode & 0x0f);
	if (len < 126) {
		hdr[1] = (uint8_t)len;
		hlen = 2;
	} else if (len <= 65535) {
		hdr[1] = 126;
		hdr[2] = (uint8_t)(len >> 8);
		hdr[3] = (uint8_t)(len & 0xff);
		hlen = 4;
	} else {
		hdr[1] = 127;
		for (int i = 0; i < 8; i++)
			hdr[2 + i] = (uint8_t)(((uint64_t)len) >> ((7 - i) * 8));
		hlen = 10;
	}
	if (tcp_write_all(fd, hdr, hlen) < 0)
		return -1;
	if (len > 0 && tcp_write_all(fd, data, len) < 0)
		return -1;
	return 0;
}

static int conn_write(struct kvm_conn *c, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	int rc = 0;

	if (c->tx_mu)
		pthread_mutex_lock(c->tx_mu);
	if (!c->is_ws) {
		rc = tcp_write_all(c->fd, p, len);
	} else {
		while (len > 0) {
			size_t chunk = (len > 262144U) ? 262144U : len;
			if (ws_send_frame(c->fd, 0x02, p, chunk) < 0) {
				rc = -1;
				break;
			}
			p += chunk;
			len -= chunk;
		}
	}
	if (c->tx_mu)
		pthread_mutex_unlock(c->tx_mu);
	return rc;
}

static int conn_read(struct kvm_conn *c, void *out, size_t len)
{
	uint8_t *dst = (uint8_t *)out;
	if (!c->is_ws)
		return tcp_read_exact(c->fd, dst, len);

	size_t got = 0;
	while (got < len) {
		if (c->ws_off < c->ws_len) {
			size_t avail = c->ws_len - c->ws_off;
			size_t take = (avail < (len - got)) ? avail : (len - got);
			memcpy(dst + got, c->ws_buf + c->ws_off, take);
			c->ws_off += take;
			got += take;
			continue;
		}

		uint8_t fh[2];
		if (tcp_read_exact(c->fd, fh, 2) < 0)
			return -1;
		uint8_t opcode = fh[0] & 0x0f;
		bool masked = (fh[1] & 0x80) != 0;
		uint64_t plen = fh[1] & 0x7f;
		if (plen == 126) {
			uint8_t ext[2];
			if (tcp_read_exact(c->fd, ext, 2) < 0)
				return -1;
			plen = ((uint64_t)ext[0] << 8) | ext[1];
		} else if (plen == 127) {
			uint8_t ext[8];
			if (tcp_read_exact(c->fd, ext, 8) < 0)
				return -1;
			plen = 0;
			for (int i = 0; i < 8; i++)
				plen = (plen << 8) | ext[i];
		}
		uint8_t mask[4] = { 0, 0, 0, 0 };
		if (masked && tcp_read_exact(c->fd, mask, 4) < 0)
			return -1;
		if (plen > sizeof(c->ws_buf))
			return -1;
		if (plen > 0 && tcp_read_exact(c->fd, c->ws_buf, (size_t)plen) < 0)
			return -1;
		if (masked) {
			for (size_t i = 0; i < (size_t)plen; i++)
				c->ws_buf[i] ^= mask[i & 3];
		}

		if (opcode == 0x08) {
			return -1;
		} else if (opcode == 0x09) {
			int prc;
			if (c->tx_mu)
				pthread_mutex_lock(c->tx_mu);
			prc = ws_send_frame(c->fd, 0x0a, c->ws_buf, (size_t)plen);
			if (c->tx_mu)
				pthread_mutex_unlock(c->tx_mu);
			if (prc < 0)
				return -1;
			continue;
		} else if (opcode == 0x0a) {
			continue;
		}
		c->ws_off = 0;
		c->ws_len = (size_t)plen;
	}
	return 0;
}

static int maybe_upgrade_ws(struct kvm_conn *c)
{
	struct pollfd pfd = { .fd = c->fd, .events = POLLIN };
	int pr = poll(&pfd, 1, 150);
	if (pr <= 0) {
		c->is_ws = false;
		return 0;
	}

	char peek[2048];
	ssize_t n = recv(c->fd, peek, sizeof(peek) - 1, MSG_PEEK);
	if (n <= 0)
		return -1;
	peek[n] = '\0';
	if (strncmp(peek, "GET ", 4) != 0) {
		c->is_ws = false;
		return 0;
	}

	char req[4096];
	size_t rlen = 0;
	while (rlen + 1 < sizeof(req)) {
		ssize_t r = recv(c->fd, req + rlen, 1, 0);
		if (r <= 0)
			return -1;
		rlen++;
		req[rlen] = '\0';
		if (rlen >= 4 && memcmp(req + rlen - 4, "\r\n\r\n", 4) == 0)
			break;
	}

	const char *hdr = strstr(req, "Sec-WebSocket-Key:");
	if (!hdr)
		hdr = strstr(req, "sec-websocket-key:");
	if (!hdr)
		return -1;
	hdr += strlen("Sec-WebSocket-Key:");
	while (*hdr == ' ' || *hdr == '\t')
		hdr++;
	const char *eol = strpbrk(hdr, "\r\n");
	if (!eol || (size_t)(eol - hdr) > 128)
		return -1;

	char key[256];
	size_t klen = (size_t)(eol - hdr);
	memcpy(key, hdr, klen);
	memcpy(key + klen, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 37);

	uint8_t sha[20];
	char accept_b64[64];
	sha1_digest((const uint8_t *)key, strlen(key), sha);
	b64_encode(sha, sizeof(sha), accept_b64);

	char resp[512];
	int resp_len = snprintf(
		resp, sizeof(resp),
		"HTTP/1.1 101 Switching Protocols\r\n"
		"Upgrade: websocket\r\n"
		"Connection: Upgrade\r\n"
		"Sec-WebSocket-Accept: %s\r\n\r\n",
		accept_b64);
	if (resp_len <= 0 || tcp_write_all(c->fd, (const uint8_t *)resp, (size_t)resp_len) < 0)
		return -1;

	c->is_ws = true;
	c->ws_off = 0;
	c->ws_len = 0;
	return 0;
}

/* --- Pre-rendered 8x8 ASCII standby banner (RGB565 LE) --- */
static const uint8_t *glyph8x8(char ch)
{
	static const uint8_t space[8] = {0};
	static const uint8_t tbl[][9] = {
		{'-', 0x00,0x00,0x00,0x7e,0x00,0x00,0x00,0x00},
		{'.', 0x00,0x00,0x00,0x00,0x00,0x00,0x18,0x00},
		{':', 0x00,0x18,0x18,0x00,0x18,0x18,0x00,0x00},
		{'/', 0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x00},
		{'(', 0x0c,0x18,0x30,0x30,0x30,0x18,0x0c,0x00},
		{')', 0x30,0x18,0x0c,0x0c,0x0c,0x18,0x30,0x00},
		{'+', 0x00,0x18,0x18,0x7e,0x18,0x18,0x00,0x00},
		{'0', 0x3c,0x66,0x6e,0x76,0x66,0x66,0x3c,0x00},
		{'1', 0x18,0x38,0x18,0x18,0x18,0x18,0x7e,0x00},
		{'2', 0x3c,0x66,0x06,0x1c,0x30,0x60,0x7e,0x00},
		{'3', 0x3c,0x66,0x06,0x1c,0x06,0x66,0x3c,0x00},
		{'4', 0x0c,0x1c,0x3c,0x6c,0x7e,0x0c,0x0c,0x00},
		{'5', 0x7e,0x60,0x7c,0x06,0x06,0x66,0x3c,0x00},
		{'6', 0x1c,0x30,0x60,0x7c,0x66,0x66,0x3c,0x00},
		{'7', 0x7e,0x66,0x0c,0x18,0x18,0x18,0x18,0x00},
		{'8', 0x3c,0x66,0x66,0x3c,0x66,0x66,0x3c,0x00},
		{'9', 0x3c,0x66,0x66,0x3e,0x06,0x0c,0x38,0x00},
		{'A', 0x18,0x3c,0x66,0x66,0x7e,0x66,0x66,0x00},
		{'B', 0x7c,0x66,0x66,0x7c,0x66,0x66,0x7c,0x00},
		{'C', 0x3c,0x66,0x60,0x60,0x60,0x66,0x3c,0x00},
		{'D', 0x78,0x6c,0x66,0x66,0x66,0x6c,0x78,0x00},
		{'E', 0x7e,0x60,0x60,0x78,0x60,0x60,0x7e,0x00},
		{'F', 0x7e,0x60,0x60,0x78,0x60,0x60,0x60,0x00},
		{'G', 0x3c,0x66,0x60,0x6e,0x66,0x66,0x3e,0x00},
		{'H', 0x66,0x66,0x66,0x7e,0x66,0x66,0x66,0x00},
		{'I', 0x3c,0x18,0x18,0x18,0x18,0x18,0x3c,0x00},
		{'K', 0x66,0x6c,0x78,0x70,0x78,0x6c,0x66,0x00},
		{'L', 0x60,0x60,0x60,0x60,0x60,0x60,0x7e,0x00},
		{'M', 0x63,0x77,0x7f,0x6b,0x63,0x63,0x63,0x00},
		{'N', 0x66,0x76,0x7e,0x7e,0x6e,0x66,0x66,0x00},
		{'O', 0x3c,0x66,0x66,0x66,0x66,0x66,0x3c,0x00},
		{'P', 0x7c,0x66,0x66,0x7c,0x60,0x60,0x60,0x00},
		{'R', 0x7c,0x66,0x66,0x7c,0x6c,0x66,0x66,0x00},
		{'S', 0x3c,0x66,0x60,0x3c,0x06,0x66,0x3c,0x00},
		{'T', 0x7e,0x18,0x18,0x18,0x18,0x18,0x18,0x00},
		{'U', 0x66,0x66,0x66,0x66,0x66,0x66,0x3c,0x00},
		{'V', 0x66,0x66,0x66,0x66,0x66,0x3c,0x18,0x00},
		{'W', 0x63,0x63,0x63,0x6b,0x7f,0x77,0x63,0x00},
		{'X', 0x66,0x66,0x3c,0x18,0x3c,0x66,0x66,0x00},
		{'Y', 0x66,0x66,0x66,0x3c,0x18,0x18,0x18,0x00},
	};
	if (ch >= 'a' && ch <= 'z')
		ch = (char)(ch - 'a' + 'A');
	for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
		if (tbl[i][0] == (uint8_t)ch)
			return &tbl[i][1];
	}
	return space;
}

static uint16_t rgb_to_565(uint8_t r, uint8_t g, uint8_t b)
{
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint16_t rgb565_to_555(uint16_t p)
{
	return (uint16_t)(((p >> 1) & 0x7fe0U) | (p & 0x001fU));
}

static void init_standby_banner(void)
{
	static const char *const lines[3] = {
		"BUILDROOT-BMC KVM - SUPERMICRO X9SCM-F",
		"NO VIDEO SIGNAL (HOST STANDBY)",
		"HID: /DEV/HIDG0 + /DEV/HIDG1 READY",
	};
	const uint16_t bg = rgb_to_565(15, 23, 42);
	const uint16_t border = rgb_to_565(56, 189, 248);
	const uint16_t fg = rgb_to_565(226, 232, 240);

	for (uint32_t y = 0; y < STANDBY_H; y++) {
		for (uint32_t x = 0; x < STANDBY_W; x++) {
			bool b = (x == 16 || x == STANDBY_W - 17 ||
				  y == 16 || y == STANDBY_H - 17);
			standby_rgb565[y * STANDBY_W + x] = b ? border : bg;
		}
	}

	const uint32_t scale = 2;
	const uint32_t start_y = 136;
	for (uint32_t li = 0; li < 3; li++) {
		size_t slen = strlen(lines[li]);
		uint32_t lw = (uint32_t)(slen * 8 * scale);
		uint32_t sx = (STANDBY_W - lw) / 2;
		uint32_t sy = start_y + li * 34;
		for (uint32_t dy = 0; dy < 8 * scale; dy++) {
			for (uint32_t dx = 0; dx < lw; dx++) {
				uint32_t ci = dx / (8 * scale);
				uint32_t gx = (dx / scale) % 8;
				uint32_t gy = dy / scale;
				const uint8_t *g = glyph8x8(lines[li][ci]);
				if (g[gy] & (0x80 >> gx)) {
					standby_rgb565[(sy + dy) * STANDBY_W + (sx + dx)] = fg;
				}
			}
		}
	}
	for (uint32_t i = 0; i < STANDBY_W * STANDBY_H; i++)
		standby_rgb555[i] = rgb565_to_555(standby_rgb565[i]);
}

/* --- RFB pixel format & dirty-tile encoding --- */
struct rfb_pf {
	uint8_t bpp;
	uint8_t depth;
	uint8_t big_endian;
	uint8_t true_color;
	uint16_t r_max, g_max, b_max;
	uint8_t r_shift, g_shift, b_shift;
};

static inline void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static inline void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static inline bool is_native_rgb565_le(const struct rfb_pf *pf)
{
	return pf->bpp == 16 && !pf->big_endian &&
	       pf->r_max == 31 && pf->g_max == 63 && pf->b_max == 31 &&
	       pf->r_shift == 11 && pf->g_shift == 5 && pf->b_shift == 0;
}

static inline bool is_native_rgb555_le(const struct rfb_pf *pf)
{
	return pf->bpp == 16 && !pf->big_endian &&
	       pf->r_max == 31 && pf->g_max == 31 && pf->b_max == 31 &&
	       pf->r_shift == 10 && pf->g_shift == 5 && pf->b_shift == 0;
}

static size_t encode_rle555_tile(uint8_t *dst, const uint16_t *fb,
				 uint16_t w, uint16_t x0, uint16_t y0,
				 uint16_t tw, uint16_t th)
{
	uint8_t *p = dst;
	uint16_t run_px = 0;
	uint16_t run_len = 0;

	for (uint16_t dy = 0; dy < th; dy++) {
		const uint16_t *row = fb + (size_t)(y0 + dy) * w + x0;
		for (uint16_t dx = 0; dx < tw; dx++) {
			uint16_t px = (uint16_t)(row[dx] & 0x7fffU);
			if (run_len == 0) {
				run_px = px;
				run_len = 1;
			} else if (px == run_px && run_len < 32767U) {
				run_len++;
			} else {
				if (run_len == 1) {
					p[0] = (uint8_t)run_px;
					p[1] = (uint8_t)(run_px >> 8);
					p += 2;
				} else if (run_len == 2) {
					p[0] = (uint8_t)run_px;
					p[1] = (uint8_t)(run_px >> 8);
					p[2] = (uint8_t)run_px;
					p[3] = (uint8_t)(run_px >> 8);
					p += 4;
				} else {
					uint16_t tag = (uint16_t)(0x8000U | run_len);
					p[0] = (uint8_t)tag;
					p[1] = (uint8_t)(tag >> 8);
					p[2] = (uint8_t)run_px;
					p[3] = (uint8_t)(run_px >> 8);
					p += 4;
				}
				run_px = px;
				run_len = 1;
			}
		}
	}
	if (run_len == 1) {
		p[0] = (uint8_t)run_px;
		p[1] = (uint8_t)(run_px >> 8);
		p += 2;
	} else if (run_len == 2) {
		p[0] = (uint8_t)run_px;
		p[1] = (uint8_t)(run_px >> 8);
		p[2] = (uint8_t)run_px;
		p[3] = (uint8_t)(run_px >> 8);
		p += 4;
	} else if (run_len > 2) {
		uint16_t tag = (uint16_t)(0x8000U | run_len);
		p[0] = (uint8_t)tag;
		p[1] = (uint8_t)(tag >> 8);
		p[2] = (uint8_t)run_px;
		p[3] = (uint8_t)(run_px >> 8);
		p += 4;
	}
	return (size_t)(p - dst);
}

static void encode_rgb565_row(uint8_t *dst, const uint16_t *src, uint16_t cnt,
			      const struct rfb_pf *pf)
{
	if (is_native_rgb565_le(pf)) {
		memcpy(dst, src, (size_t)cnt * 2U);
		return;
	}
	uint32_t bypp = (pf->bpp == 16) ? 2U : 4U;
	bool fast_xrgb32 = (pf->bpp == 32 && !pf->big_endian &&
			    pf->r_max == 255 && pf->g_max == 255 && pf->b_max == 255 &&
			    pf->r_shift == 16 && pf->g_shift == 8 && pf->b_shift == 0);

	for (uint16_t i = 0; i < cnt; i++) {
		uint16_t rgb565 = src[i];
		uint8_t r = (uint8_t)(((rgb565 >> 11) & 0x1f) * 255U / 31U);
		uint8_t g = (uint8_t)(((rgb565 >> 5) & 0x3f) * 255U / 63U);
		uint8_t b = (uint8_t)((rgb565 & 0x1f) * 255U / 31U);
		if (fast_xrgb32) {
			dst[0] = b;
			dst[1] = g;
			dst[2] = r;
			dst[3] = 255;
		} else {
			uint32_t rv = ((uint32_t)r * pf->r_max + 127U) / 255U;
			uint32_t gv = ((uint32_t)g * pf->g_max + 127U) / 255U;
			uint32_t bv = ((uint32_t)b * pf->b_max + 127U) / 255U;
			uint32_t px = (rv << pf->r_shift) | (gv << pf->g_shift) | (bv << pf->b_shift);
			if (pf->bpp == 16) {
				if (pf->big_endian) {
					dst[0] = (uint8_t)(px >> 8);
					dst[1] = (uint8_t)px;
				} else {
					dst[0] = (uint8_t)px;
					dst[1] = (uint8_t)(px >> 8);
				}
			} else if (pf->big_endian) {
				dst[0] = (uint8_t)(px >> 24);
				dst[1] = (uint8_t)(px >> 16);
				dst[2] = (uint8_t)(px >> 8);
				dst[3] = (uint8_t)px;
			} else {
				dst[0] = (uint8_t)px;
				dst[1] = (uint8_t)(px >> 8);
				dst[2] = (uint8_t)(px >> 16);
				dst[3] = (uint8_t)(px >> 24);
			}
		}
		dst += bypp;
	}
}

struct fb_session {
	uint16_t cur_w;
	uint16_t cur_h;
	bool have_prev;
	bool prev_was_standby;
	bool use_desktop_size;
	bool use_rle555;
	uint16_t *cur_fb;
	uint16_t *prev_fb;
	uint8_t *tile_buf;
	uint8_t *tx_buf;
	size_t tx_cap;
};

static int ensure_tx_cap(struct fb_session *fs, size_t need)
{
	if (need <= fs->tx_cap)
		return 0;
	size_t ncap = fs->tx_cap ? fs->tx_cap : (256U * 1024U);
	while (ncap < need)
		ncap *= 2U;
	uint8_t *nb = realloc(fs->tx_buf, ncap);
	if (!nb)
		return -1;
	fs->tx_buf = nb;
	fs->tx_cap = ncap;
	return 0;
}

static void sleep_ms(int ms)
{
	struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

static inline uint16_t rgb555_to_565(uint16_t p)
{
	uint16_t r = (uint16_t)((p & 0x7c00U) << 1);
	uint16_t g = (uint16_t)(((p & 0x03e0U) << 1) | ((p & 0x0200U) >> 4));
	uint16_t b = (uint16_t)(p & 0x001fU);
	return (uint16_t)(r | g | b);
}

static int pread_full(int fd, void *buf, size_t len, off_t off)
{
	uint8_t *p = (uint8_t *)buf;
	size_t done = 0;

	while (done < len) {
		ssize_t r = pread(fd, p + done, len - done, off + (off_t)done);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			return -1;
		done += (size_t)r;
	}
	return 0;
}

static int send_framebuffer(struct kvm_conn *c, int vcd_fd, size_t vcd_fb_sz,
			    const struct rfb_pf *pf, struct fb_session *fs,
			    bool incremental)
{
	bool live_ok = false;
	bool native555 = is_native_rgb555_le(pf);
	bool use_hw_diff = false;
	uint16_t w = STANDBY_W;
	uint16_t h = STANDBY_H;
	uint32_t cap_stride = 0;
	struct wpcm450_vcd_diff vcd_diff = {0};

	if (vcd_fd >= 0 && vcd_fb_sz > 0) {
		struct wpcm450_vcd_cap cap = {
			.compare = (incremental && fs->have_prev && !fs->prev_was_standby) ? 1U : 0U
		};
		if (ioctl(vcd_fd, VCD_IOC_CAPTURE, &cap) == 0 &&
		    cap.status != 0 && cap.width >= 320 && cap.height >= 200 &&
		    cap.width <= MAX_W && cap.height <= MAX_H &&
		    (size_t)cap.stride * cap.height <= vcd_fb_sz) {
			live_ok = true;
			w = (uint16_t)cap.width;
			h = (uint16_t)cap.height;
			cap_stride = cap.stride;
		}
	}

	if (!live_ok && incremental && fs->have_prev && fs->prev_was_standby &&
	    fs->cur_w == STANDBY_W && fs->cur_h == STANDBY_H) {
		sleep_ms(80);
		uint8_t empty[4] = { 0, 0, 0, 0 };
		return conn_write(c, empty, sizeof(empty));
	}

	bool resized = (w != fs->cur_w || h != fs->cur_h);
	bool full = !incremental || !fs->have_prev || resized;
	fs->cur_w = w;
	fs->cur_h = h;

	uint16_t tx_cnt = (uint16_t)((w + TILE_SZ - 1U) / TILE_SZ);
	uint16_t ty_cnt = (uint16_t)((h + TILE_SZ - 1U) / TILE_SZ);
	uint8_t dirty[(MAX_W / TILE_SZ) * (MAX_H / TILE_SZ)];
	uint16_t n_dirty = 0;

	if (!live_ok) {
		const uint16_t *sb = native555 ? standby_rgb555 : standby_rgb565;
		memcpy(fs->cur_fb, sb, (size_t)STANDBY_W * STANDBY_H * 2U);
		for (uint16_t ty = 0; ty < ty_cnt; ty++) {
			uint16_t y0 = (uint16_t)(ty * TILE_SZ);
			uint16_t th = (uint16_t)((y0 + TILE_SZ <= h) ? (uint16_t)TILE_SZ : (uint16_t)(h - y0));
			for (uint16_t tx = 0; tx < tx_cnt; tx++) {
				uint16_t x0 = (uint16_t)(tx * TILE_SZ);
				uint16_t tw = (uint16_t)((x0 + TILE_SZ <= w) ? (uint16_t)TILE_SZ : (uint16_t)(w - x0));
				bool chg = full;
				if (!chg) {
					for (uint16_t dy = 0; dy < th; dy++) {
						size_t off = (size_t)(y0 + dy) * w + x0;
						if (memcmp(fs->cur_fb + off, fs->prev_fb + off,
							   (size_t)tw * 2U) != 0) {
							chg = true;
							break;
						}
					}
				}
				uint16_t tidx = (uint16_t)(ty * tx_cnt + tx);
				dirty[tidx] = chg ? 1 : 0;
				if (chg)
					n_dirty++;
			}
		}
	} else {
		if (!full && ioctl(vcd_fd, VCD_IOC_GET_DIFF, &vcd_diff) == 0)
			use_hw_diff = true;

		if (full || !use_hw_diff) {
			if (cap_stride == (uint32_t)w * 2U) {
				if (pread_full(vcd_fd, fs->cur_fb, (size_t)w * h * 2U, 0) < 0)
					return -1;
			} else {
				for (uint16_t y = 0; y < h; y++) {
					if (pread_full(vcd_fd, fs->cur_fb + (size_t)y * w,
						       (size_t)w * 2U, (off_t)((size_t)y * cap_stride)) < 0)
						return -1;
				}
			}
			if (!native555) {
				size_t npix = (size_t)w * h;
				for (size_t i = 0; i < npix; i++)
					fs->cur_fb[i] = rgb555_to_565(fs->cur_fb[i]);
			}
			for (uint16_t i = 0; i < tx_cnt * ty_cnt; i++) {
				dirty[i] = 1;
				n_dirty++;
			}
		} else {
			for (uint16_t ty = 0; ty < ty_cnt; ty++) {
				uint16_t y0 = (uint16_t)(ty * TILE_SZ);
				uint16_t th = (uint16_t)((y0 + TILE_SZ <= h) ? (uint16_t)TILE_SZ : (uint16_t)(h - y0));
				uint16_t tx = 0;
				while (tx < tx_cnt) {
					uint16_t tidx = (uint16_t)(ty * tx_cnt + tx);
					uint8_t is_d = ((tidx >> 3) < VCD_DIFF_SIZE)
						? (uint8_t)((vcd_diff.bytes[tidx >> 3] >> (tidx & 7U)) & 1U)
						: 1U;
					dirty[tidx] = is_d;
					if (!is_d) {
						tx++;
						continue;
					}
					n_dirty++;
					uint16_t tx_start = tx;
					tx++;
					while (tx < tx_cnt) {
						uint16_t tidx2 = (uint16_t)(ty * tx_cnt + tx);
						uint8_t is_d2 = ((tidx2 >> 3) < VCD_DIFF_SIZE)
							? (uint8_t)((vcd_diff.bytes[tidx2 >> 3] >> (tidx2 & 7U)) & 1U)
							: 1U;
						if (!is_d2)
							break;
						dirty[tidx2] = 1;
						n_dirty++;
						tx++;
					}
					uint16_t x_start = (uint16_t)(tx_start * TILE_SZ);
					uint16_t x_end = (uint16_t)(tx * TILE_SZ);
					if (x_end > w)
						x_end = w;
					uint16_t span_w = (uint16_t)(x_end - x_start);
					for (uint16_t dy = 0; dy < th; dy++) {
						uint16_t y = (uint16_t)(y0 + dy);
						uint16_t *dst = fs->cur_fb + (size_t)y * w + x_start;
						if (pread_full(vcd_fd, dst, (size_t)span_w * 2U,
							       (off_t)((size_t)y * cap_stride + (size_t)x_start * 2U)) < 0)
							return -1;
						if (!native555) {
							for (uint16_t i = 0; i < span_w; i++)
								dst[i] = rgb555_to_565(dst[i]);
						}
					}
				}
			}
		}
	}

	if (n_dirty == 0 && !(resized && fs->use_desktop_size)) {
		if (incremental)
			sleep_ms(6);
		uint8_t empty[4] = { 0, 0, 0, 0 };
		return conn_write(c, empty, sizeof(empty));
	}

	uint16_t nrects = n_dirty + ((resized && fs->use_desktop_size) ? 1U : 0U);
	uint32_t bypp = (pf->bpp == 16) ? 2U : 4U;
	size_t worst_tile = 16U + (size_t)TILE_SZ * TILE_SZ * bypp;
	size_t tx_off = 0;
	if (ensure_tx_cap(fs, 16U + (size_t)nrects * worst_tile) < 0)
		return -1;

	fs->tx_buf[0] = 0;
	fs->tx_buf[1] = 0;
	put_be16(fs->tx_buf + 2, nrects);
	tx_off = 4;

	if (resized && fs->use_desktop_size) {
		uint8_t *ds = fs->tx_buf + tx_off;
		put_be16(ds + 0, 0);
		put_be16(ds + 2, 0);
		put_be16(ds + 4, w);
		put_be16(ds + 6, h);
		put_be32(ds + 8, (uint32_t)RFB_ENC_DESK_SZ);
		tx_off += 12;
	}

	bool send_rle = native555 && fs->use_rle555;
	for (uint16_t ty = 0; ty < ty_cnt; ty++) {
		uint16_t y0 = (uint16_t)(ty * TILE_SZ);
		uint16_t th = (uint16_t)((y0 + TILE_SZ <= h) ? (uint16_t)TILE_SZ : (uint16_t)(h - y0));
		for (uint16_t tx = 0; tx < tx_cnt; tx++) {
			uint16_t tidx = (uint16_t)(ty * tx_cnt + tx);
			if (!dirty[tidx])
				continue;
			uint16_t x0 = (uint16_t)(tx * TILE_SZ);
			uint16_t tw = (uint16_t)((x0 + TILE_SZ <= w) ? (uint16_t)TILE_SZ : (uint16_t)(w - x0));

			uint8_t *rect = fs->tx_buf + tx_off;
			put_be16(rect + 0, x0);
			put_be16(rect + 2, y0);
			put_be16(rect + 4, tw);
			put_be16(rect + 6, th);

			if (send_rle) {
				put_be32(rect + 8, (uint32_t)RFB_ENC_RLE555);
				size_t rlen = encode_rle555_tile(rect + 16, fs->cur_fb,
								 w, x0, y0, tw, th);
				put_be32(rect + 12, (uint32_t)rlen);
				tx_off += 16U + rlen;
				for (uint16_t dy = 0; dy < th; dy++) {
					size_t off = (size_t)(y0 + dy) * w + x0;
					memcpy(fs->prev_fb + off, fs->cur_fb + off, (size_t)tw * 2U);
				}
			} else {
				put_be32(rect + 8, RFB_ENC_RAW);
				uint8_t *dst = rect + 12;
				for (uint16_t dy = 0; dy < th; dy++) {
					size_t off = (size_t)(y0 + dy) * w + x0;
					encode_rgb565_row(dst, fs->cur_fb + off, tw, pf);
					memcpy(fs->prev_fb + off, fs->cur_fb + off, (size_t)tw * 2U);
					dst += (size_t)tw * bypp;
				}
				tx_off += 12U + (size_t)tw * th * bypp;
			}
		}
	}

	if (conn_write(c, fs->tx_buf, tx_off) < 0)
		return -1;

	fs->have_prev = true;
	fs->prev_was_standby = !live_ok;
	return 0;
}

/* --- X11 KeySym -> USB HID Boot Keyboard Usage + Modifiers --- */
struct hid_kbd_state {
	int fd;
	uint8_t mods;
	uint8_t keys[6];
	uint8_t last_rpt[8];
	bool have_last;
};

static uint8_t keysym_mod_bit(uint32_t ks)
{
	switch (ks) {
	case 0xffe3: return 0x01; /* Control_L */
	case 0xffe1: return 0x02; /* Shift_L */
	case 0xffe9: return 0x04; /* Alt_L */
	case 0xffeb: return 0x08; /* Super_L */
	case 0xffe4: return 0x10; /* Control_R */
	case 0xffe2: return 0x20; /* Shift_R */
	case 0xffea: return 0x40; /* Alt_R */
	case 0xffec: return 0x80; /* Super_R */
	default: return 0;
	}
}

static uint8_t keysym_to_usage(uint32_t ks)
{
	if (ks >= 'a' && ks <= 'z')
		return (uint8_t)(0x04 + (ks - 'a'));
	if (ks >= 'A' && ks <= 'Z')
		return (uint8_t)(0x04 + (ks - 'A'));
	if (ks >= '1' && ks <= '9')
		return (uint8_t)(0x1e + (ks - '1'));
	if (ks == '0')
		return 0x27;
	if (ks >= 0xffbe && ks <= 0xffc9)
		return (uint8_t)(0x3a + (ks - 0xffbe)); /* F1..F12 */

	if (ks >= 0xffb1 && ks <= 0xffb9)
		return (uint8_t)(0x59 + (ks - 0xffb1)); /* KP_1..KP_9 */

	switch (ks) {
	case 0xff0d: return 0x28; /* Return */
	case 0xff8d: return 0x58; /* KP_Enter */
	case 0xffaf: return 0x54; /* KP_Divide */
	case 0xffaa: return 0x55; /* KP_Multiply */
	case 0xffad: return 0x56; /* KP_Subtract */
	case 0xffab: return 0x57; /* KP_Add */
	case 0xffb0: return 0x62; /* KP_0 */
	case 0xffae: return 0x63; /* KP_Decimal */
	case 0xff1b: return 0x29; /* Escape */
	case 0xff08: return 0x2a; /* BackSpace */
	case 0xff09: return 0x2b; /* Tab */
	case ' ':    return 0x2c;
	case '-': case '_': return 0x2d;
	case '=': case '+': return 0x2e;
	case '[': case '{': return 0x2f;
	case ']': case '}': return 0x30;
	case '\\': case '|': return 0x31;
	case ';': case ':': return 0x33;
	case '\'': case '"': return 0x34;
	case '`': case '~': return 0x35;
	case ',': case '<': return 0x36;
	case '.': case '>': return 0x37;
	case '/': case '?': return 0x38;
	case '!': return 0x1e;
	case '@': return 0x1f;
	case '#': return 0x20;
	case '$': return 0x21;
	case '%': return 0x22;
	case '^': return 0x23;
	case '&': return 0x24;
	case '*': return 0x25;
	case '(': return 0x26;
	case ')': return 0x27;
	case 0xffe5: return 0x39; /* CapsLock */
	case 0xff63: return 0x49; /* Insert */
	case 0xff50: return 0x4a; /* Home */
	case 0xff55: return 0x4b; /* Page_Up */
	case 0xffff: return 0x4c; /* Delete */
	case 0xff57: return 0x4d; /* End */
	case 0xff56: return 0x4e; /* Page_Down */
	case 0xff53: return 0x4f; /* Right */
	case 0xff51: return 0x50; /* Left */
	case 0xff54: return 0x51; /* Down */
	case 0xff52: return 0x52; /* Up */
	case 0xff7f: return 0x53; /* Num_Lock */
	case 0xff61: return 0x46; /* Print */
	case 0xff14: return 0x47; /* Scroll_Lock */
	case 0xff13: return 0x48; /* Pause */
	case 0xff67: return 0x65; /* Menu */
	default: return 0;
	}
}

static int hid_write_retry(int *fd, const char *path, const uint8_t *buf,
			   size_t len, bool critical)
{
	if (*fd < 0)
		*fd = open(path, O_WRONLY | O_NONBLOCK);
	if (*fd < 0)
		return -1;

	int max_tries = critical ? 120 : 40;
	int poll_ms = 4;

	flock(*fd, LOCK_EX);
	for (int attempt = 0; attempt < max_tries; attempt++) {
		ssize_t wr = write(*fd, buf, len);
		if (wr == (ssize_t)len) {
			flock(*fd, LOCK_UN);
			return 0;
		}
		if (wr < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				struct pollfd pfd = { .fd = *fd, .events = POLLOUT };
				poll(&pfd, 1, poll_ms);
				continue;
			}
			if (errno == ENODEV || errno == ESHUTDOWN ||
			    errno == EPIPE || errno == EBADF) {
				flock(*fd, LOCK_UN);
				close(*fd);
				*fd = open(path, O_WRONLY | O_NONBLOCK);
				if (*fd < 0)
					return -1;
				flock(*fd, LOCK_EX);
				continue;
			}
		}
		break;
	}
	flock(*fd, LOCK_UN);
	return -1;
}

struct hid_kbd_job {
	uint8_t rpt[8];
	bool critical;
};

#define HID_KBD_Q_CAP 64

struct client_ctx {
	struct kvm_conn c;
	int vcd_fd;
	size_t vcd_fb_sz;
	pthread_mutex_t tx_mu;
	pthread_mutex_t req_mu;
	pthread_cond_t req_cv;
	bool req_pending;
	bool req_full;
	bool closing;
	bool pf_reset;
	struct rfb_pf pf;
	struct fb_session fs;

	/* Dedicated async HID writer so key/mouse I/O never stalls RX/video */
	int kbd_fd;
	int mse_fd;
	pthread_mutex_t hid_mu;
	pthread_cond_t hid_cv;
	struct hid_kbd_job kbd_q[HID_KBD_Q_CAP];
	uint32_t kbd_head;
	uint32_t kbd_tail;
	bool mse_pending;
	uint8_t mse_rpt[6];
};

static void hid_enqueue_kbd(struct client_ctx *ctx, const uint8_t rpt[8],
			    bool critical)
{
	pthread_mutex_lock(&ctx->hid_mu);
	uint32_t next_tail = (ctx->kbd_tail + 1U) % HID_KBD_Q_CAP;
	if (next_tail == ctx->kbd_head) {
		if (!critical) {
			pthread_mutex_unlock(&ctx->hid_mu);
			return;
		}
		/* Make room for critical keyup / release-all */
		ctx->kbd_head = (ctx->kbd_head + 1U) % HID_KBD_Q_CAP;
	}
	memcpy(ctx->kbd_q[ctx->kbd_tail].rpt, rpt, 8U);
	ctx->kbd_q[ctx->kbd_tail].critical = critical;
	ctx->kbd_tail = next_tail;
	pthread_cond_signal(&ctx->hid_cv);
	pthread_mutex_unlock(&ctx->hid_mu);
}

static void hid_enqueue_mouse(struct client_ctx *ctx, uint8_t rfb_btn,
			      uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
	if (w == 0 || h == 0)
		return;
	uint8_t btn = 0;
	if (rfb_btn & 0x01)
		btn |= 0x01; /* Left */
	if (rfb_btn & 0x04)
		btn |= 0x02; /* Right */
	if (rfb_btn & 0x02)
		btn |= 0x04; /* Middle */
	int8_t wheel = 0;
	if (rfb_btn & 0x08)
		wheel = 1;
	else if (rfb_btn & 0x10)
		wheel = -1;

	uint32_t ax = ((uint32_t)x * 32767U) / (uint32_t)w;
	uint32_t ay = ((uint32_t)y * 32767U) / (uint32_t)h;
	if (ax > 32767U)
		ax = 32767U;
	if (ay > 32767U)
		ay = 32767U;

	uint8_t rpt[6] = {
		btn,
		(uint8_t)(ax & 0xff), (uint8_t)((ax >> 8) & 0x7f),
		(uint8_t)(ay & 0xff), (uint8_t)((ay >> 8) & 0x7f),
		(uint8_t)wheel
	};
	pthread_mutex_lock(&ctx->hid_mu);
	memcpy(ctx->mse_rpt, rpt, sizeof(rpt));
	ctx->mse_pending = true;
	pthread_cond_signal(&ctx->hid_cv);
	pthread_mutex_unlock(&ctx->hid_mu);
}

static void hid_queue_release_all(struct client_ctx *ctx, struct hid_kbd_state *st)
{
	st->mods = 0;
	memset(st->keys, 0, sizeof(st->keys));
	memset(st->last_rpt, 0, sizeof(st->last_rpt));
	st->have_last = true;
	uint8_t rel[8] = {0};
	hid_enqueue_kbd(ctx, rel, true);
}

static void hid_queue_key(struct client_ctx *ctx, struct hid_kbd_state *st,
			  bool down, uint32_t ks)
{
	if (ks == 0xffffffU) {
		hid_queue_release_all(ctx, st);
		return;
	}
	uint8_t mb = keysym_mod_bit(ks);
	if (mb) {
		if (down)
			st->mods |= mb;
		else
			st->mods &= (uint8_t)~mb;
	} else {
		uint8_t u = keysym_to_usage(ks);
		if (!u)
			return;
		if (down) {
			bool present = false;
			for (int i = 0; i < 6; i++) {
				if (st->keys[i] == u)
					present = true;
			}
			if (!present) {
				for (int i = 0; i < 6; i++) {
					if (st->keys[i] == 0) {
						st->keys[i] = u;
						break;
					}
				}
			}
		} else {
			for (int i = 0; i < 6; i++) {
				if (st->keys[i] == u)
					st->keys[i] = 0;
			}
		}
	}
	uint8_t rpt[8] = { st->mods, 0, st->keys[0], st->keys[1], st->keys[2],
			   st->keys[3], st->keys[4], st->keys[5] };
	if (st->have_last && memcmp(rpt, st->last_rpt, sizeof(rpt)) == 0)
		return;
	memcpy(st->last_rpt, rpt, sizeof(rpt));
	st->have_last = true;
	hid_enqueue_kbd(ctx, rpt, !down);
}

static void *hid_tx_thread(void *arg)
{
	struct client_ctx *ctx = arg;

	while (true) {
		struct hid_kbd_job job;
		bool do_kbd = false;
		uint8_t mrpt[6];
		bool do_mse = false;

		pthread_mutex_lock(&ctx->hid_mu);
		while (ctx->kbd_head == ctx->kbd_tail && !ctx->mse_pending &&
		       !__atomic_load_n(&ctx->closing, __ATOMIC_ACQUIRE) && running) {
			pthread_cond_wait(&ctx->hid_cv, &ctx->hid_mu);
		}
		if (ctx->kbd_head != ctx->kbd_tail) {
			job = ctx->kbd_q[ctx->kbd_head];
			ctx->kbd_head = (ctx->kbd_head + 1U) % HID_KBD_Q_CAP;
			do_kbd = true;
		} else if (ctx->mse_pending) {
			memcpy(mrpt, ctx->mse_rpt, sizeof(mrpt));
			ctx->mse_pending = false;
			do_mse = true;
		} else if (__atomic_load_n(&ctx->closing, __ATOMIC_ACQUIRE) || !running) {
			pthread_mutex_unlock(&ctx->hid_mu);
			break;
		}
		pthread_mutex_unlock(&ctx->hid_mu);

		if (do_kbd)
			hid_write_retry(&ctx->kbd_fd, HID_KBD_DEV, job.rpt, 8U, job.critical);
		if (do_mse)
			hid_write_retry(&ctx->mse_fd, HID_MSE_DEV, mrpt, 6U, false);
	}
	return NULL;
}

static void *video_tx_thread(void *arg)
{
	struct client_ctx *ctx = arg;

	while (running) {
		pthread_mutex_lock(&ctx->req_mu);
		while (!ctx->req_pending && !__atomic_load_n(&ctx->closing, __ATOMIC_ACQUIRE) && running)
			pthread_cond_wait(&ctx->req_cv, &ctx->req_mu);
		if (__atomic_load_n(&ctx->closing, __ATOMIC_ACQUIRE) || !running) {
			pthread_mutex_unlock(&ctx->req_mu);
			break;
		}
		bool full = ctx->req_full || ctx->pf_reset;
		struct rfb_pf pf = ctx->pf;
		if (ctx->pf_reset)
			ctx->fs.have_prev = false;
		ctx->req_pending = false;
		ctx->req_full = false;
		ctx->pf_reset = false;
		pthread_mutex_unlock(&ctx->req_mu);

		if (send_framebuffer(&ctx->c, ctx->vcd_fd, ctx->vcd_fb_sz,
				     &pf, &ctx->fs, !full) < 0) {
			pthread_mutex_lock(&ctx->req_mu);
			__atomic_store_n(&ctx->closing, true, __ATOMIC_RELEASE);
			pthread_mutex_unlock(&ctx->req_mu);
			pthread_mutex_lock(&ctx->hid_mu);
			pthread_cond_signal(&ctx->hid_cv);
			pthread_mutex_unlock(&ctx->hid_mu);
			shutdown(ctx->c.fd, SHUT_RDWR);
			break;
		}
	}
	return NULL;
}

static void serve_client(int cfd, int vcd_fd, size_t vcd_fb_sz,
			 int kbd_fd, int mse_fd)
{
	struct timeval tv_rx = { .tv_sec = 120, .tv_usec = 0 };
	struct timeval tv_tx = { .tv_sec = 10, .tv_usec = 0 };
	setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv_rx, sizeof(tv_rx));
	setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv_tx, sizeof(tv_tx));

	struct client_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.c.fd = cfd;
	ctx.vcd_fd = vcd_fd;
	ctx.vcd_fb_sz = vcd_fb_sz;
	ctx.kbd_fd = kbd_fd;
	ctx.mse_fd = mse_fd;
	pthread_mutex_init(&ctx.tx_mu, NULL);
	pthread_mutex_init(&ctx.req_mu, NULL);
	pthread_cond_init(&ctx.req_cv, NULL);
	pthread_mutex_init(&ctx.hid_mu, NULL);
	pthread_cond_init(&ctx.hid_cv, NULL);
	ctx.c.tx_mu = &ctx.tx_mu;

	if (maybe_upgrade_ws(&ctx.c) < 0)
		return;

	if (conn_write(&ctx.c, "RFB 003.008\n", 12) < 0)
		return;

	uint8_t cver[12];
	if (conn_read(&ctx.c, cver, 12) < 0)
		return;
	if (memcmp(cver, "RFB ", 4) != 0)
		return;

	/* RFB 3.8 Security: 1 type (None = 1) */
	if (cver[10] >= '7') {
		uint8_t sec_list[2] = { 1, 1 };
		uint8_t sec_choice = 0;
		uint8_t sec_ok[4] = { 0, 0, 0, 0 };
		if (conn_write(&ctx.c, sec_list, 2) < 0)
			return;
		if (conn_read(&ctx.c, &sec_choice, 1) < 0 || sec_choice != 1)
			return;
		if (conn_write(&ctx.c, sec_ok, 4) < 0)
			return;
	} else {
		uint8_t sec_ok[4] = { 0, 0, 0, 1 };
		if (conn_write(&ctx.c, sec_ok, 4) < 0)
			return;
	}

	uint8_t shared = 0;
	if (conn_read(&ctx.c, &shared, 1) < 0)
		return;

	uint16_t init_w = STANDBY_W, init_h = STANDBY_H;
	if (vcd_fd >= 0) {
		struct wpcm450_vcd_info info = {0};
		if (ioctl(vcd_fd, VCD_IOC_GET_INFO, &info) == 0 &&
		    info.signal_ok && info.width >= 320 && info.height >= 200 &&
		    info.width <= MAX_W && info.height <= MAX_H) {
			init_w = (uint16_t)info.width;
			init_h = (uint16_t)info.height;
		}
	}

	ctx.pf = (struct rfb_pf){
		.bpp = 32, .depth = 24, .big_endian = 0, .true_color = 1,
		.r_max = 255, .g_max = 255, .b_max = 255,
		.r_shift = 16, .g_shift = 8, .b_shift = 0,
	};

	const char *name = "buildroot-bmc X9SCM-F KVM";
	size_t nlen = strlen(name);
	uint8_t sinit[24 + 32];
	memset(sinit, 0, sizeof(sinit));
	put_be16(sinit + 0, init_w);
	put_be16(sinit + 2, init_h);
	sinit[4] = ctx.pf.bpp;
	sinit[5] = ctx.pf.depth;
	sinit[6] = ctx.pf.big_endian;
	sinit[7] = ctx.pf.true_color;
	put_be16(sinit + 8, ctx.pf.r_max);
	put_be16(sinit + 10, ctx.pf.g_max);
	put_be16(sinit + 12, ctx.pf.b_max);
	sinit[14] = ctx.pf.r_shift;
	sinit[15] = ctx.pf.g_shift;
	sinit[16] = ctx.pf.b_shift;
	put_be32(sinit + 20, (uint32_t)nlen);
	memcpy(sinit + 24, name, nlen);
	if (conn_write(&ctx.c, sinit, 24 + nlen) < 0)
		return;

	ctx.fs.cur_w = init_w;
	ctx.fs.cur_h = init_h;
	ctx.fs.cur_fb = malloc((size_t)MAX_W * MAX_H * 2U);
	ctx.fs.prev_fb = calloc((size_t)MAX_W * MAX_H, 2U);
	ctx.fs.tile_buf = malloc(16U + (size_t)TILE_SZ * TILE_SZ * 4U);
	if (!ctx.fs.cur_fb || !ctx.fs.prev_fb || !ctx.fs.tile_buf)
		goto out_free;

	pthread_t tx_tid, hid_tid;
	if (pthread_create(&tx_tid, NULL, video_tx_thread, &ctx) != 0)
		goto out_free;
	if (pthread_create(&hid_tid, NULL, hid_tx_thread, &ctx) != 0) {
		pthread_mutex_lock(&ctx.req_mu);
		__atomic_store_n(&ctx.closing, true, __ATOMIC_RELEASE);
		pthread_cond_signal(&ctx.req_cv);
		pthread_mutex_unlock(&ctx.req_mu);
		pthread_join(tx_tid, NULL);
		goto out_free;
	}

	struct hid_kbd_state kbd = { .fd = kbd_fd };
	while (running) {
		uint8_t mtype = 0;
		if (conn_read(&ctx.c, &mtype, 1) < 0)
			break;

		if (mtype == 0) { /* SetPixelFormat */
			uint8_t buf[19];
			if (conn_read(&ctx.c, buf, sizeof(buf)) < 0)
				break;
			if (buf[3] == 16 || buf[3] == 32) {
				pthread_mutex_lock(&ctx.req_mu);
				ctx.pf.bpp = buf[3];
				ctx.pf.depth = buf[4];
				ctx.pf.big_endian = buf[5];
				ctx.pf.true_color = buf[6];
				ctx.pf.r_max = (uint16_t)((buf[7] << 8) | buf[8]);
				ctx.pf.g_max = (uint16_t)((buf[9] << 8) | buf[10]);
				ctx.pf.b_max = (uint16_t)((buf[11] << 8) | buf[12]);
				ctx.pf.r_shift = buf[13];
				ctx.pf.g_shift = buf[14];
				ctx.pf.b_shift = buf[15];
				ctx.pf_reset = true;
				pthread_mutex_unlock(&ctx.req_mu);
			}
		} else if (mtype == 2) { /* SetEncodings */
			uint8_t buf[3];
			if (conn_read(&ctx.c, buf, 3) < 0)
				break;
			uint16_t nenc = (uint16_t)((buf[1] << 8) | buf[2]);
			for (uint16_t i = 0; i < nenc; i++) {
				uint8_t enc[4];
				if (conn_read(&ctx.c, enc, 4) < 0)
					goto out_join;
				int32_t e = (int32_t)(((uint32_t)enc[0] << 24) |
						      ((uint32_t)enc[1] << 16) |
						      ((uint32_t)enc[2] << 8) |
						      (uint32_t)enc[3]);
				pthread_mutex_lock(&ctx.req_mu);
				if (e == RFB_ENC_DESK_SZ)
					ctx.fs.use_desktop_size = true;
				else if (e == RFB_ENC_RLE555)
					ctx.fs.use_rle555 = true;
				pthread_mutex_unlock(&ctx.req_mu);
			}
		} else if (mtype == 3) { /* FramebufferUpdateRequest (non-blocking signal!) */
			uint8_t req[9];
			if (conn_read(&ctx.c, req, sizeof(req)) < 0)
				break;
			pthread_mutex_lock(&ctx.req_mu);
			ctx.req_pending = true;
			if (req[0] == 0)
				ctx.req_full = true;
			pthread_cond_signal(&ctx.req_cv);
			pthread_mutex_unlock(&ctx.req_mu);
		} else if (mtype == 4) { /* KeyEvent -> queued async (<0.1ms) */
			uint8_t ev[7];
			if (conn_read(&ctx.c, ev, sizeof(ev)) < 0)
				break;
			uint32_t ks = ((uint32_t)ev[3] << 24) |
				      ((uint32_t)ev[4] << 16) |
				      ((uint32_t)ev[5] << 8) |
				      (uint32_t)ev[6];
			hid_queue_key(&ctx, &kbd, ev[0] != 0, ks);
		} else if (mtype == 5) { /* PointerEvent -> coalesced async */
			uint8_t ev[5];
			if (conn_read(&ctx.c, ev, sizeof(ev)) < 0)
				break;
			uint16_t mx = (uint16_t)((ev[1] << 8) | ev[2]);
			uint16_t my = (uint16_t)((ev[3] << 8) | ev[4]);
			pthread_mutex_lock(&ctx.req_mu);
			uint16_t cw = ctx.fs.cur_w;
			uint16_t ch = ctx.fs.cur_h;
			pthread_mutex_unlock(&ctx.req_mu);
			hid_enqueue_mouse(&ctx, ev[0], mx, my, cw, ch);
		} else if (mtype == 6) { /* ClientCutText */
			uint8_t hdr[7];
			if (conn_read(&ctx.c, hdr, sizeof(hdr)) < 0)
				break;
			uint32_t tlen = ((uint32_t)hdr[3] << 24) |
					((uint32_t)hdr[4] << 16) |
					((uint32_t)hdr[5] << 8) |
					(uint32_t)hdr[6];
			while (tlen > 0) {
				uint8_t dump[256];
				size_t take = tlen > sizeof(dump) ? sizeof(dump) : tlen;
				if (conn_read(&ctx.c, dump, take) < 0)
					goto out_join;
				tlen -= (uint32_t)take;
			}
		} else {
			break;
		}
	}

out_join:
	if (kbd.mods || kbd.keys[0] || kbd.keys[1] || kbd.keys[2] ||
	    kbd.keys[3] || kbd.keys[4] || kbd.keys[5]) {
		hid_queue_release_all(&ctx, &kbd);
	}

	pthread_mutex_lock(&ctx.req_mu);
	__atomic_store_n(&ctx.closing, true, __ATOMIC_RELEASE);
	pthread_cond_signal(&ctx.req_cv);
	pthread_mutex_unlock(&ctx.req_mu);

	pthread_mutex_lock(&ctx.hid_mu);
	pthread_cond_signal(&ctx.hid_cv);
	pthread_mutex_unlock(&ctx.hid_mu);

	pthread_join(tx_tid, NULL);
	pthread_join(hid_tid, NULL);

out_free:
	free(ctx.fs.cur_fb);
	free(ctx.fs.prev_fb);
	free(ctx.fs.tile_buf);
	free(ctx.fs.tx_buf);
	pthread_cond_destroy(&ctx.hid_cv);
	pthread_mutex_destroy(&ctx.hid_mu);
	pthread_cond_destroy(&ctx.req_cv);
	pthread_mutex_destroy(&ctx.req_mu);
	pthread_mutex_destroy(&ctx.tx_mu);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);
	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	init_standby_banner();

	int vcd_fd = open(VCD_DEV, O_RDWR);
	size_t vcd_fb_sz = 0;
	if (vcd_fd >= 0) {
		struct wpcm450_vcd_info info = {0};
		if (ioctl(vcd_fd, VCD_IOC_GET_INFO, &info) == 0 && info.fb_size > 0)
			vcd_fb_sz = info.fb_size;
	}

	int kbd_fd = open(HID_KBD_DEV, O_WRONLY | O_NONBLOCK);
	int mse_fd = open(HID_MSE_DEV, O_WRONLY | O_NONBLOCK);

	int srv = socket(AF_INET, SOCK_STREAM, 0);
	if (srv < 0) {
		perror("socket");
		return 1;
	}
	int one = 1;
	setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(KVM_PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("bind");
		close(srv);
		return 1;
	}
	if (listen(srv, 8) < 0) {
		perror("listen");
		close(srv);
		return 1;
	}

	pid_t children[MAX_KVM_CLIENTS] = {0};
	while (running) {
		int cfd = accept(srv, NULL, NULL);
		if (cfd < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		int nodelay = 1;
		int keepalive = 1;
		int sndbuf = 262144;
		setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
		setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
		setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

		/* Reap finished workers cleanly via kill(0) + cap concurrency */
		int free_slot = -1;
		for (int i = 0; i < MAX_KVM_CLIENTS; i++) {
			if (children[i] > 0 && kill(children[i], 0) < 0 && errno == ESRCH)
				children[i] = 0;
			if (children[i] == 0 && free_slot < 0)
				free_slot = i;
		}
		if (free_slot < 0) {
			kill(children[0], SIGTERM);
			for (int i = 0; i < MAX_KVM_CLIENTS - 1; i++)
				children[i] = children[i + 1];
			free_slot = MAX_KVM_CLIENTS - 1;
			children[free_slot] = 0;
		}

		pid_t pid = fork();
		if (pid == 0) {
			close(srv);
			serve_client(cfd, vcd_fd, vcd_fb_sz, kbd_fd, mse_fd);
			close(cfd);
			_exit(0);
		}
		if (pid > 0)
			children[free_slot] = pid;
		close(cfd);
	}

	for (int i = 0; i < MAX_KVM_CLIENTS; i++) {
		if (children[i] > 0) {
			kill(children[i], SIGTERM);
			waitpid(children[i], NULL, 0);
		}
	}

	close(srv);
	if (kbd_fd >= 0)
		close(kbd_fd);
	if (mse_fd >= 0)
		close(mse_fd);
	if (vcd_fd >= 0)
		close(vcd_fd);
	return 0;
}
