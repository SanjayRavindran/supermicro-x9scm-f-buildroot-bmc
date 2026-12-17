/*
 * bmc-sold: Lightweight RFC 6455 WebSocket-to-TCP bridge for Host SOL
 * Listens on TCP :2201 and bridges WebSocket frames to ser2net (127.0.0.1:2200 -> /dev/ttyS1).
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define SOL_WS_PORT     2201
#define SOL_TCP_PORT    2200
#define MAX_SOL_CLIENTS 2

static volatile sig_atomic_t running = 1;

static void on_sig(int sig)
{
	(void)sig;
	running = 0;
}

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

static int tcp_write_all(int fd, const uint8_t *buf, size_t len)
{
	size_t sent = 0;
	while (sent < len) {
		ssize_t w = send(fd, buf + sent, len - sent, 0);
		if (w <= 0) {
			if (w < 0 && errno == EINTR)
				continue;
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
				struct pollfd pfd = { .fd = fd, .events = POLLOUT };
				poll(&pfd, 1, 200);
				continue;
			}
			return -1;
		}
		sent += (size_t)w;
	}
	return 0;
}

static int tcp_read_exact(int fd, uint8_t *buf, size_t len)
{
	size_t got = 0;
	while (got < len) {
		ssize_t r = recv(fd, buf + got, len - got, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
				struct pollfd pfd = { .fd = fd, .events = POLLIN };
				if (poll(&pfd, 1, 2000) <= 0)
					return -1;
				continue;
			}
			return -1;
		}
		got += (size_t)r;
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

static int ws_handshake(int cfd)
{
	char req[4096];
	size_t rlen = 0;
	while (rlen + 1 < sizeof(req)) {
		ssize_t r = recv(cfd, req + rlen, 1, 0);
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
	if (resp_len <= 0 || tcp_write_all(cfd, (const uint8_t *)resp, (size_t)resp_len) < 0)
		return -1;
	return 0;
}

static int connect_ser2net(void)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(SOL_TCP_PORT),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void serve_client(int cfd)
{
	if (ws_handshake(cfd) < 0)
		return;

	int sfd = connect_ser2net();
	if (sfd < 0) {
		const char *err = "\r\n[SOL bridge error: ser2net 127.0.0.1:2200 unreachable]\r\n";
		ws_send_frame(cfd, 0x02, (const uint8_t *)err, strlen(err));
		ws_send_frame(cfd, 0x08, NULL, 0);
		return;
	}

	uint8_t sbuf[4096], wbuf[8192];
	while (running) {
		struct pollfd pfds[2] = {
			{ .fd = cfd, .events = POLLIN },
			{ .fd = sfd, .events = POLLIN },
		};
		int pr = poll(pfds, 2, 30000);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pr == 0)
			continue;

		if (pfds[1].revents & (POLLIN | POLLERR | POLLHUP)) {
			ssize_t n = recv(sfd, sbuf, sizeof(sbuf), 0);
			if (n <= 0)
				break;
			if (ws_send_frame(cfd, 0x02, sbuf, (size_t)n) < 0)
				break;
		}

		if (pfds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
			uint8_t fh[2];
			if (tcp_read_exact(cfd, fh, 2) < 0)
				break;
			uint8_t opcode = fh[0] & 0x0f;
			bool masked = (fh[1] & 0x80) != 0;
			uint64_t plen = fh[1] & 0x7f;
			if (plen == 126) {
				uint8_t ext[2];
				if (tcp_read_exact(cfd, ext, 2) < 0)
					break;
				plen = ((uint64_t)ext[0] << 8) | ext[1];
			} else if (plen == 127) {
				uint8_t ext[8];
				if (tcp_read_exact(cfd, ext, 8) < 0)
					break;
				plen = 0;
				for (int i = 0; i < 8; i++)
					plen = (plen << 8) | ext[i];
			}
			uint8_t mask[4] = {0};
			if (masked && tcp_read_exact(cfd, mask, 4) < 0)
				break;
			if (plen > sizeof(wbuf))
				break;
			if (plen > 0 && tcp_read_exact(cfd, wbuf, (size_t)plen) < 0)
				break;
			if (masked) {
				for (size_t i = 0; i < (size_t)plen; i++)
					wbuf[i] ^= mask[i & 3];
			}
			if (opcode == 0x08) {
				ws_send_frame(cfd, 0x08, NULL, 0);
				break;
			} else if (opcode == 0x09) {
				if (ws_send_frame(cfd, 0x0a, wbuf, (size_t)plen) < 0)
					break;
			} else if (opcode == 0x01 || opcode == 0x02) {
				if (plen > 0 && tcp_write_all(sfd, wbuf, (size_t)plen) < 0)
					break;
			}
		}
	}

	close(sfd);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);
	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	int srv = socket(AF_INET, SOCK_STREAM, 0);
	if (srv < 0)
		return 1;
	int one = 1;
	setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(SOL_WS_PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(srv);
		return 1;
	}
	if (listen(srv, 4) < 0) {
		close(srv);
		return 1;
	}

	pid_t children[MAX_SOL_CLIENTS] = {0};
	while (running) {
		int cfd = accept(srv, NULL, NULL);
		if (cfd < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		int nodelay = 1, keepalive = 1;
		setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
		setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));

		int free_slot = -1;
		for (int i = 0; i < MAX_SOL_CLIENTS; i++) {
			if (children[i] > 0 && kill(children[i], 0) < 0 && errno == ESRCH)
				children[i] = 0;
			if (children[i] == 0 && free_slot < 0)
				free_slot = i;
		}
		if (free_slot < 0) {
			kill(children[0], SIGTERM);
			for (int i = 0; i < MAX_SOL_CLIENTS - 1; i++)
				children[i] = children[i + 1];
			free_slot = MAX_SOL_CLIENTS - 1;
			children[free_slot] = 0;
		}

		pid_t pid = fork();
		if (pid == 0) {
			close(srv);
			serve_client(cfd);
			close(cfd);
			_exit(0);
		}
		if (pid > 0)
			children[free_slot] = pid;
		close(cfd);
	}

	for (int i = 0; i < MAX_SOL_CLIENTS; i++) {
		if (children[i] > 0) {
			kill(children[i], SIGTERM);
			waitpid(children[i], NULL, 0);
		}
	}
	close(srv);
	return 0;
}