/*
 * bmc-http-nbd: Lightweight read-only HTTP Range -> Linux /dev/nbd0 block bridge
 * Streams multi-GB ISO images directly over HTTP/1.1 Range requests using
 * ~1 MiB of BMC RAM (32 x 32 KiB LRU cache) for USB mass_storage virtual CD-ROM.
 */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/nbd.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef NBD_FLAG_HAS_FLAGS
#define NBD_FLAG_HAS_FLAGS (1 << 0)
#endif
#ifndef NBD_FLAG_READ_ONLY
#define NBD_FLAG_READ_ONLY (1 << 1)
#endif

#define INFO_PATH "/var/run/bmc-http-nbd.info"
#define CACHE_BLK_SZ (32U * 1024U)
#define CACHE_SLOTS 32U

struct http_url {
	char host[256];
	char port[16];
	char path[1024];
};

struct cache_slot {
	bool valid;
	uint64_t blk_idx;
	uint32_t stamp;
	uint8_t data[CACHE_BLK_SZ];
};

static volatile sig_atomic_t keep_running = 1;

static void on_term(int sig)
{
	(void)sig;
	keep_running = 0;
}

static uint64_t be64_to_cpu(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t be32_to_cpu(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void cpu_to_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static int parse_http_url(const char *url, struct http_url *u)
{
	if (strncmp(url, "http://", 7) != 0)
		return -1;
	const char *hp = url + 7;
	const char *slash = strchr(hp, '/');
	const char *hend = slash ? slash : (hp + strlen(hp));
	const char *colon = NULL;
	for (const char *q = hp; q < hend; q++) {
		if (*q == ':') {
			colon = q;
			break;
		}
	}
	memset(u, 0, sizeof(*u));
	if (colon) {
		size_t hl = (size_t)(colon - hp);
		size_t pl = (size_t)(hend - colon - 1);
		if (hl == 0 || hl >= sizeof(u->host) || pl == 0 || pl >= sizeof(u->port))
			return -1;
		memcpy(u->host, hp, hl);
		memcpy(u->port, colon + 1, pl);
	} else {
		size_t hl = (size_t)(hend - hp);
		if (hl == 0 || hl >= sizeof(u->host))
			return -1;
		memcpy(u->host, hp, hl);
		snprintf(u->port, sizeof(u->port), "80");
	}
	if (slash)
		snprintf(u->path, sizeof(u->path), "%s", slash);
	else
		snprintf(u->path, sizeof(u->path), "/");
	return 0;
}

static int read_exact(int fd, void *buf, size_t len)
{
	uint8_t *p = (uint8_t *)buf;
	size_t got = 0;
	while (got < len) {
		ssize_t r = read(fd, p + got, len - got);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		got += (size_t)r;
	}
	return 0;
}

static int write_exact(int fd, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t sent = 0;
	while (sent < len) {
		ssize_t w = write(fd, p + sent, len - sent);
		if (w <= 0) {
			if (w < 0 && errno == EINTR)
				continue;
			return -1;
		}
		sent += (size_t)w;
	}
	return 0;
}

static int tcp_connect_http(const struct http_url *u)
{
	struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
	struct addrinfo *res = NULL;
	if (getaddrinfo(u->host, u->port, &hints, &res) != 0 || !res)
		return -1;
	int fd = -1;
	for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
		fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (fd < 0)
			continue;
		struct timeval tv = { .tv_sec = 12, .tv_usec = 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		int nodelay = 1;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
		if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
			break;
		close(fd);
		fd = -1;
	}
	freeaddrinfo(res);
	return fd;
}

struct http_resp_hdr {
	int status;
	uint64_t content_len;
	uint64_t total_len;
	bool conn_close;
	char location[1024];
};

static int read_http_headers(int fd, struct http_resp_hdr *hdr, uint8_t *extra, size_t *extra_len)
{
	char raw[8192];
	size_t used = 0;
	ssize_t hdr_end = -1;

	while (used + 1 < sizeof(raw)) {
		ssize_t r = recv(fd, raw + used, sizeof(raw) - 1 - used, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			return -1;
		}
		used += (size_t)r;
		raw[used] = '\0';
		char *p = strstr(raw, "\r\n\r\n");
		if (p) {
			hdr_end = (ssize_t)(p - raw) + 4;
			break;
		}
	}
	if (hdr_end < 0)
		return -1;

	memset(hdr, 0, sizeof(*hdr));
	size_t rem = used - (size_t)hdr_end;
	if (rem > 0 && extra && extra_len) {
		memcpy(extra, raw + hdr_end, rem);
		*extra_len = rem;
	} else if (extra_len) {
		*extra_len = 0;
	}

	raw[hdr_end - 2] = '\0';
	char *save = NULL;
	char *line = strtok_r(raw, "\r\n", &save);
	if (!line)
		return -1;
	if (sscanf(line, "HTTP/%*d.%*d %d", &hdr->status) != 1)
		return -1;

	while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
		if (strncasecmp(line, "Content-Length:", 15) == 0) {
			hdr->content_len = strtoull(line + 15, NULL, 10);
		} else if (strncasecmp(line, "Content-Range:", 14) == 0) {
			const char *sl = strchr(line + 14, '/');
			if (sl && sl[1] != '*')
				hdr->total_len = strtoull(sl + 1, NULL, 10);
		} else if (strncasecmp(line, "Connection:", 11) == 0) {
			if (strstr(line + 11, "close") || strstr(line + 11, "Close"))
				hdr->conn_close = true;
		} else if (strncasecmp(line, "Location:", 9) == 0) {
			const char *v = line + 9;
			while (*v == ' ' || *v == '\t')
				v++;
			snprintf(hdr->location, sizeof(hdr->location), "%s", v);
		}
	}
	return 0;
}

static int probe_http_iso(const char *orig_url, char *final_url, size_t final_sz,
			  struct http_url *out_u, uint64_t *out_size)
{
	char cur[1280];
	snprintf(cur, sizeof(cur), "%s", orig_url);

	for (int hops = 0; hops < 6; hops++) {
		struct http_url u;
		if (parse_http_url(cur, &u) < 0) {
			fprintf(stderr, "Unsupported URL (only http:// supported): %s\n", cur);
			return -1;
		}
		int fd = tcp_connect_http(&u);
		if (fd < 0) {
			fprintf(stderr, "Failed to connect to %s:%s\n", u.host, u.port);
			return -1;
		}
		char req[1536];
		int n = snprintf(req, sizeof(req),
				 "GET %s HTTP/1.1\r\n"
				 "Host: %s\r\n"
				 "Range: bytes=0-511\r\n"
				 "Connection: close\r\n\r\n",
				 u.path, u.host);
		if (n <= 0 || write_exact(fd, req, (size_t)n) < 0) {
			close(fd);
			return -1;
		}
		struct http_resp_hdr hdr;
		uint8_t extra[8192];
		size_t elen = 0;
		int rc = read_http_headers(fd, &hdr, extra, &elen);
		close(fd);
		if (rc < 0)
			return -1;

		if (hdr.status >= 300 && hdr.status < 400 && hdr.location[0]) {
			if (strncmp(hdr.location, "http://", 7) == 0) {
				snprintf(cur, sizeof(cur), "%s", hdr.location);
			} else if (hdr.location[0] == '/') {
				snprintf(cur, sizeof(cur), "http://%s:%s%s", u.host, u.port, hdr.location);
			} else {
				fprintf(stderr, "Unsupported redirect Location: %s\n", hdr.location);
				return -1;
			}
			continue;
		}

		if (hdr.status != 206 || hdr.total_len < 32768ULL) {
			fprintf(stderr, "Server did not return HTTP 206 Range + valid size (status=%d total=%llu)\n",
				hdr.status, (unsigned long long)hdr.total_len);
			return -1;
		}
		*out_u = u;
		*out_size = hdr.total_len;
		snprintf(final_url, final_sz, "%s", cur);
		return 0;
	}
	fprintf(stderr, "Too many HTTP redirects\n");
	return -1;
}

static int http_fetch_range(int *sock_fd, const struct http_url *u,
			    uint64_t off, uint32_t len, uint8_t *dst)
{
	for (int attempt = 0; attempt < 3; attempt++) {
		if (*sock_fd < 0) {
			*sock_fd = tcp_connect_http(u);
			if (*sock_fd < 0)
				continue;
		}
		char req[1536];
		int n = snprintf(req, sizeof(req),
				 "GET %s HTTP/1.1\r\n"
				 "Host: %s\r\n"
				 "Range: bytes=%llu-%llu\r\n"
				 "Connection: keep-alive\r\n\r\n",
				 u->path, u->host,
				 (unsigned long long)off,
				 (unsigned long long)(off + len - 1U));
		if (n <= 0 || write_exact(*sock_fd, req, (size_t)n) < 0) {
			close(*sock_fd);
			*sock_fd = -1;
			continue;
		}
		struct http_resp_hdr hdr;
		uint8_t extra[8192];
		size_t elen = 0;
		if (read_http_headers(*sock_fd, &hdr, extra, &elen) < 0 ||
		    (hdr.status != 206 && hdr.status != 200)) {
			close(*sock_fd);
			*sock_fd = -1;
			continue;
		}
		if (hdr.content_len > 0 && hdr.content_len < len) {
			close(*sock_fd);
			*sock_fd = -1;
			continue;
		}
		size_t take = (elen > len) ? len : elen;
		if (take > 0)
			memcpy(dst, extra, take);
		if (take < len) {
			if (read_exact(*sock_fd, dst + take, len - take) < 0) {
				close(*sock_fd);
				*sock_fd = -1;
				continue;
			}
		}
		if (hdr.conn_close) {
			close(*sock_fd);
			*sock_fd = -1;
		}
		return 0;
	}
	return -1;
}

static int stop_nbd(const char *dev)
{
	int fd = open(dev, O_RDWR);
	if (fd >= 0) {
		ioctl(fd, NBD_DISCONNECT);
		usleep(100000);
		ioctl(fd, NBD_CLEAR_QUE);
		ioctl(fd, NBD_CLEAR_SOCK);
		close(fd);
	}
	FILE *f = fopen(INFO_PATH, "r");
	if (f) {
		char line[256];
		pid_t pid = 0;
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "pid=", 4) == 0)
				pid = (pid_t)strtol(line + 4, NULL, 10);
		}
		fclose(f);
		if (pid > 1) {
			kill(pid, SIGTERM);
			usleep(100000);
			kill(pid, SIGKILL);
		}
		unlink(INFO_PATH);
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--stop") == 0) {
		const char *dev = (argc >= 3) ? argv[2] : "/dev/nbd0";
		return stop_nbd(dev);
	}
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <http://host/image.iso> [/dev/nbd0]\n"
				"       %s --stop [/dev/nbd0]\n", argv[0], argv[0]);
		return 2;
	}

	const char *req_url = argv[1];
	const char *dev = (argc >= 3) ? argv[2] : "/dev/nbd0";

	stop_nbd(dev);

	struct http_url u;
	char final_url[1280];
	uint64_t total_size = 0;
	if (probe_http_iso(req_url, final_url, sizeof(final_url), &u, &total_size) < 0)
		return 1;

	uint32_t blksize = ((total_size % 2048ULL) == 0) ? 2048U : 512U;
	uint64_t blocks = total_size / blksize;
	if (blocks == 0) {
		fprintf(stderr, "ISO image too small (%llu bytes)\n", (unsigned long long)total_size);
		return 1;
	}

	int nbd_fd = open(dev, O_RDWR);
	if (nbd_fd < 0) {
		perror("open nbd");
		return 1;
	}

	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
		perror("socketpair");
		close(nbd_fd);
		return 1;
	}

	ioctl(nbd_fd, NBD_CLEAR_QUE);
	ioctl(nbd_fd, NBD_CLEAR_SOCK);
	if (ioctl(nbd_fd, NBD_SET_BLKSIZE, (unsigned long)blksize) < 0 ||
	    ioctl(nbd_fd, NBD_SET_SIZE_BLOCKS, (unsigned long)blocks) < 0 ||
	    ioctl(nbd_fd, NBD_SET_FLAGS, (unsigned long)(NBD_FLAG_HAS_FLAGS | NBD_FLAG_READ_ONLY)) < 0 ||
	    ioctl(nbd_fd, NBD_SET_TIMEOUT, 30UL) < 0 ||
	    ioctl(nbd_fd, NBD_SET_SOCK, sv[0]) < 0) {
		perror("nbd ioctl setup");
		close(sv[0]);
		close(sv[1]);
		close(nbd_fd);
		return 1;
	}

	pid_t daemon_pid = fork();
	if (daemon_pid < 0) {
		perror("fork");
		return 1;
	}

	if (daemon_pid > 0) {
		close(sv[0]);
		close(sv[1]);
		close(nbd_fd);
		for (int i = 0; i < 30; i++) {
			struct stat st;
			if (stat(INFO_PATH, &st) == 0)
				return 0;
			usleep(100000);
		}
		fprintf(stderr, "Timed out waiting for bmc-http-nbd daemon\n");
		return 1;
	}

	setsid();
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);

	int devnull = open("/dev/null", O_RDWR);
	if (devnull >= 0) {
		dup2(devnull, STDIN_FILENO);
		dup2(devnull, STDOUT_FILENO);
		dup2(devnull, STDERR_FILENO);
		if (devnull > 2)
			close(devnull);
	}

	pid_t do_it_pid = fork();
	if (do_it_pid == 0) {
		close(sv[1]);
		ioctl(nbd_fd, NBD_DO_IT);
		ioctl(nbd_fd, NBD_CLEAR_QUE);
		ioctl(nbd_fd, NBD_CLEAR_SOCK);
		close(sv[0]);
		close(nbd_fd);
		_exit(0);
	}

	close(sv[0]);
	close(nbd_fd);

	FILE *inf = fopen(INFO_PATH, "w");
	if (inf) {
		fprintf(inf, "url=%s\nsize=%llu\nblksize=%u\npid=%ld\ndev=%s\n",
			final_url, (unsigned long long)total_size, blksize,
			(long)getpid(), dev);
		fclose(inf);
	}

	struct cache_slot *cache = calloc(CACHE_SLOTS, sizeof(*cache));
	uint32_t stamp = 1;
	int http_fd = -1;
	uint8_t *io_buf = malloc(128U * 1024U);
	size_t io_cap = io_buf ? (128U * 1024U) : 0;

	while (keep_running) {
		uint8_t req[28];
		if (read_exact(sv[1], req, sizeof(req)) < 0)
			break;
		uint32_t magic = be32_to_cpu(req + 0);
		uint32_t rtype = be32_to_cpu(req + 4);
		uint64_t from = be64_to_cpu(req + 16);
		uint32_t rlen = be32_to_cpu(req + 24);
		if (magic != NBD_REQUEST_MAGIC)
			break;
		if (rtype == NBD_CMD_DISC)
			break;

		uint8_t rep[16] = {0};
		cpu_to_be32(rep + 0, NBD_REPLY_MAGIC);
		memcpy(rep + 8, req + 8, 8);

		if (rtype != NBD_CMD_READ || !cache || from + rlen > total_size) {
			cpu_to_be32(rep + 4, (rtype == NBD_CMD_FLUSH) ? 0U : (uint32_t)EIO);
			if (write_exact(sv[1], rep, sizeof(rep)) < 0)
				break;
			continue;
		}

		if (rlen > io_cap) {
			uint8_t *nb = realloc(io_buf, rlen);
			if (!nb) {
				cpu_to_be32(rep + 4, (uint32_t)ENOMEM);
				write_exact(sv[1], rep, sizeof(rep));
				continue;
			}
			io_buf = nb;
			io_cap = rlen;
		}

		bool ok = true;
		uint32_t done = 0;
		while (done < rlen) {
			uint64_t pos = from + done;
			uint64_t blk = pos / CACHE_BLK_SZ;
			uint32_t boff = (uint32_t)(pos % CACHE_BLK_SZ);
			uint32_t chunk = CACHE_BLK_SZ - boff;
			if (chunk > rlen - done)
				chunk = rlen - done;

			int hit = -1;
			int lru = 0;
			uint32_t min_s = 0xffffffffU;
			for (uint32_t i = 0; i < CACHE_SLOTS; i++) {
				if (cache[i].valid && cache[i].blk_idx == blk) {
					hit = (int)i;
					break;
				}
				if (!cache[i].valid) {
					lru = (int)i;
					min_s = 0;
				} else if (cache[i].stamp < min_s) {
					min_s = cache[i].stamp;
					lru = (int)i;
				}
			}

			if (hit < 0) {
				uint64_t f_off = blk * CACHE_BLK_SZ;
				uint64_t rem = (total_size > f_off) ? (total_size - f_off) : 0;
				uint32_t flen = (rem >= CACHE_BLK_SZ) ? CACHE_BLK_SZ : (uint32_t)rem;
				if (http_fetch_range(&http_fd, &u, f_off, flen, cache[lru].data) < 0) {
					ok = false;
					break;
				}
				if (flen < CACHE_BLK_SZ)
					memset(cache[lru].data + flen, 0, CACHE_BLK_SZ - flen);
				cache[lru].valid = true;
				cache[lru].blk_idx = blk;
				hit = lru;
			}
			cache[hit].stamp = stamp++;
			memcpy(io_buf + done, cache[hit].data + boff, chunk);
			done += chunk;
		}

		if (!ok) {
			cpu_to_be32(rep + 4, (uint32_t)EIO);
			if (write_exact(sv[1], rep, sizeof(rep)) < 0)
				break;
			continue;
		}

		cpu_to_be32(rep + 4, 0);
		if (write_exact(sv[1], rep, sizeof(rep)) < 0)
			break;
		if (rlen > 0 && write_exact(sv[1], io_buf, rlen) < 0)
			break;
	}

	if (http_fd >= 0)
		close(http_fd);
	close(sv[1]);
	free(io_buf);
	free(cache);
	unlink(INFO_PATH);
	if (do_it_pid > 0)
		waitpid(do_it_pid, NULL, 0);
	return 0;
}
