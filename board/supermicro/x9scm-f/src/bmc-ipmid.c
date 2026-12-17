/*
 * bmc-ipmid: Lightweight RMCP + IPMI v1.5 UDP :623 & LPC KCS daemon for new-bmc
 * Bridges IPMI LAN/KCS requests to new-bmc CLI helpers and live hwmon/ADC sysfs.
 */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define IPMI_PORT      623
#define IPMI_CONF_PATH "/etc/new-bmc/ipmi.conf"
#define IPMI_KCS_DEV   "/dev/ipmi-kcs1"

static volatile sig_atomic_t running = 1;
static uint8_t bmc_global_enables = 0x00;

static void on_sig(int sig)
{
	(void)sig;
	running = 0;
}

/* --- Compact RFC 1321 MD5 for IPMI v1.5 authcode --- */
static uint32_t md5_rotl(uint32_t x, uint32_t n)
{
	return (x << n) | (x >> (32 - n));
}

static void md5_digest(const uint8_t *msg, size_t len, uint8_t out[16])
{
	static const uint32_t k[64] = {
		0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
		0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
		0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
		0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
		0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
		0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
		0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
		0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
		0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
		0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
		0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
		0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
		0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
		0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
		0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
		0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U
	};
	static const uint32_t r[64] = {
		7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
		5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
		4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
		6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
	};
	size_t nlen = ((len + 8) / 64 + 1) * 64;
	uint8_t *buf = calloc(1, nlen);
	if (!buf)
		return;
	memcpy(buf, msg, len);
	buf[len] = 0x80;
	uint64_t blen = (uint64_t)len * 8ULL;
	memcpy(buf + nlen - 8, &blen, 8);

	uint32_t h0 = 0x67452301U, h1 = 0xefcdab89U, h2 = 0x98badcfeU, h3 = 0x10325476U;
	for (size_t off = 0; off < nlen; off += 64) {
		uint32_t w[16];
		memcpy(w, buf + off, 64);
		uint32_t a = h0, b = h1, c = h2, d = h3;
		for (int i = 0; i < 64; i++) {
			uint32_t f, g;
			if (i < 16) {
				f = (b & c) | ((~b) & d);
				g = (uint32_t)i;
			} else if (i < 32) {
				f = (d & b) | ((~d) & c);
				g = (uint32_t)((5 * i + 1) % 16);
			} else if (i < 48) {
				f = b ^ c ^ d;
				g = (uint32_t)((3 * i + 5) % 16);
			} else {
				f = c ^ (b | (~d));
				g = (uint32_t)((7 * i) % 16);
			}
			uint32_t tmp = d;
			d = c;
			c = b;
			b = b + md5_rotl(a + f + k[i] + w[g], r[i]);
			a = tmp;
		}
		h0 += a;
		h1 += b;
		h2 += c;
		h3 += d;
	}
	free(buf);
	memcpy(out + 0, &h0, 4);
	memcpy(out + 4, &h1, 4);
	memcpy(out + 8, &h2, 4);
	memcpy(out + 12, &h3, 4);
}

static void ipmi_auth_md5(const uint8_t pw16[16], uint32_t sid,
			  const uint8_t *msg, size_t mlen, uint32_t seq,
			  uint8_t out[16])
{
	uint8_t buf[16 + 4 + 256 + 4 + 16];
	if (mlen > 256)
		mlen = 256;
	size_t off = 0;
	memcpy(buf + off, pw16, 16); off += 16;
	memcpy(buf + off, &sid, 4);  off += 4;
	memcpy(buf + off, msg, mlen); off += mlen;
	memcpy(buf + off, &seq, 4);  off += 4;
	memcpy(buf + off, pw16, 16); off += 16;
	md5_digest(buf, off, out);
}

/* --- Runtime configuration & helpers --- */
struct ipmi_cfg {
	char user[17];
	uint8_t pw16[16];
};

static void load_cfg(struct ipmi_cfg *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	snprintf(cfg->user, sizeof(cfg->user), "admin");
	memcpy(cfg->pw16, "newbmc", 6);

	FILE *f = fopen(IPMI_CONF_PATH, "r");
	if (!f)
		return;
	char line[128];
	while (fgets(line, sizeof(line), f)) {
		size_t l = strlen(line);
		while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r'))
			line[--l] = '\0';
		if (strncmp(line, "user=", 5) == 0) {
			memset(cfg->user, 0, sizeof(cfg->user));
			snprintf(cfg->user, sizeof(cfg->user), "%s", line + 5);
		} else if (strncmp(line, "pass=", 5) == 0) {
			memset(cfg->pw16, 0, sizeof(cfg->pw16));
			size_t pl = strlen(line + 5);
			if (pl > 16)
				pl = 16;
			memcpy(cfg->pw16, line + 5, pl);
		}
	}
	fclose(f);
}

static bool read_int_file(const char *path, int *out)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	int v = 0;
	bool ok = (fscanf(f, "%d", &v) == 1);
	fclose(f);
	if (ok)
		*out = v;
	return ok;
}

static int run_cmd_capture(const char *cmd, char *out, size_t out_sz)
{
	FILE *p = popen(cmd, "r");
	if (!p)
		return -1;
	size_t n = fread(out, 1, out_sz - 1, p);
	out[n] = '\0';
	int st = pclose(p);
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool chassis_is_on(void)
{
	char buf[32];
	if (run_cmd_capture("bmc-power status 2>/dev/null", buf, sizeof(buf)) != 0)
		return false;
	return strncmp(buf, "on", 2) == 0;
}

/* --- FRU Inventory (loads /nv/fru.bin or /var/lib/new-bmc/fru.bin, else built-in Supermicro X9SCM-F) --- */
static uint8_t fru_buf[1024];
static size_t fru_len = 0;

static void init_fru_data(void)
{
	static const char *const paths[] = {
		"/nv/fru.bin",
		"/var/lib/new-bmc/fru.bin",
	};
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		FILE *f = fopen(paths[i], "rb");
		if (!f)
			continue;
		size_t n = fread(fru_buf, 1, sizeof(fru_buf), f);
		fclose(f);
		if (n >= 16) {
			fru_len = n;
			return;
		}
	}

	/* Construct a valid IPMI v1.0 FRU image (8B common header + 48B board area = 56B) */
	memset(fru_buf, 0, 56);
	fru_buf[0] = 0x01; /* Common Header v1 */
	fru_buf[3] = 0x01; /* Board Info Area starts at offset 8 */
	uint8_t sum = 0;
	for (int i = 0; i < 7; i++)
		sum = (uint8_t)(sum + fru_buf[i]);
	fru_buf[7] = (uint8_t)(0 - sum);

	uint8_t *b = fru_buf + 8;
	b[0] = 0x01; /* Board Info v1 */
	b[1] = 0x06; /* 6 * 8 = 48 bytes */
	b[2] = 0x00; /* English */
	size_t p = 6;
	const char *mfg = "Supermicro";
	const char *prod = "X9SCM-F";
	const char *part = "X9SCM-F";
	b[p++] = (uint8_t)(0xc0 | strlen(mfg));
	memcpy(b + p, mfg, strlen(mfg)); p += strlen(mfg);
	b[p++] = (uint8_t)(0xc0 | strlen(prod));
	memcpy(b + p, prod, strlen(prod)); p += strlen(prod);
	b[p++] = 0xc0; /* Serial empty */
	b[p++] = (uint8_t)(0xc0 | strlen(part));
	memcpy(b + p, part, strlen(part)); p += strlen(part);
	b[p++] = 0xc0; /* FRU File ID empty */
	b[p++] = 0xc1; /* End of fields */
	sum = 0;
	for (int i = 0; i < 47; i++)
		sum = (uint8_t)(sum + b[i]);
	b[47] = (uint8_t)(0 - sum);
	fru_len = 56;
}

static uint8_t chassis_policy_bits(void)
{
	char buf[32] = {0};
	if (run_cmd_capture("cat /var/lib/new-bmc/config/power-policy /etc/new-bmc/power-policy 2>/dev/null | head -n1", buf, sizeof(buf)) == 0) {
		if (strncmp(buf, "restore", 7) == 0)
			return (1U << 5);
		if (strncmp(buf, "always-on", 9) == 0)
			return (2U << 5);
	}
	return 0x00; /* always-off */
}

/* --- Built-in Sensor & SDR Table --- */
struct sdr_entry {
	uint16_t rec_id;
	uint8_t snum;
	uint8_t entity;
	uint8_t stype;
	uint8_t ev_type;
	uint8_t unit2;
	uint8_t m_val;
	int16_t b_val;
	uint8_t exp_byte;
	const char *name;
};

static const struct sdr_entry sdrs[] = {
	{ 1, 0x01, 0x07, 0x01, 0x01, 0x01,   1,    0, 0x00, "System Temp" },
	{ 2, 0x02, 0x07, 0x01, 0x01, 0x01,   1,    0, 0x00, "Peripheral Temp" },
	{ 3, 0x03, 0x03, 0x01, 0x01, 0x01,   1,    0, 0x00, "CPU Temp" },
	{ 4, 0x10, 0x1d, 0x04, 0x01, 0x12, 100,    0, 0x00, "FAN 1" },
	{ 5, 0x11, 0x1d, 0x04, 0x01, 0x12, 100,    0, 0x00, "FAN A" },
	{ 6, 0x12, 0x1d, 0x04, 0x01, 0x12, 100,    0, 0x00, "FAN 2" },
	{ 7, 0x13, 0x1d, 0x04, 0x01, 0x12, 100,    0, 0x00, "FAN 3" },
	{ 8, 0x14, 0x1d, 0x04, 0x01, 0x12, 100,    0, 0x00, "FAN 4" },
	{ 9, 0x21, 0x07, 0x02, 0x01, 0x04,   8,    0, 0xd0, "Vcore" },
	{10, 0x22, 0x07, 0x02, 0x01, 0x04,  53,    0, 0xd0, "+12V" },
	{11, 0x23, 0x07, 0x02, 0x01, 0x04,  16,    0, 0xd0, "+3.3VCC" },
	{12, 0x24, 0x07, 0x02, 0x01, 0x04,   8,    0, 0xd0, "VDIMM" },
	{13, 0x25, 0x07, 0x02, 0x01, 0x04,  32,    0, 0xd0, "+5VCC" },
	{14, 0x26, 0x07, 0x02, 0x01, 0x04, 194, -476, 0xd2, "-12V" },
	{15, 0x27, 0x07, 0x02, 0x01, 0x04,  16,    0, 0xd0, "AVCC" },
	{16, 0x4f, 0x07, 0x02, 0x01, 0x04,  16,    0, 0xd0, "3VSB" },
	{17, 0x50, 0x07, 0x02, 0x01, 0x04,  16,    0, 0xd0, "VBAT" },
	{18, 0x51, 0x07, 0x05, 0x6f, 0x00,   1,    0, 0x00, "Chassis Intru" },
};
#define NUM_SDRS (sizeof(sdrs) / sizeof(sdrs[0]))

static size_t build_sdr_record(size_t idx, uint8_t out[96])
{
	const struct sdr_entry *e = &sdrs[idx];
	uint16_t b10 = (uint16_t)(e->b_val & 0x3ff);
	size_t nlen = strlen(e->name);
	if (nlen > 16)
		nlen = 16;
	memset(out, 0, 48 + nlen);
	out[0] = (uint8_t)(e->rec_id & 0xff);
	out[1] = (uint8_t)(e->rec_id >> 8);
	out[2] = 0x51;
	out[3] = 0x01; /* Full Sensor Record */
	out[4] = (uint8_t)(43 + nlen);
	out[5] = 0x20;
	out[6] = 0x00;
	out[7] = e->snum;
	out[8] = e->entity;
	out[9] = 0x01;
	out[10] = 0x7f;
	out[11] = 0x40;
	out[12] = e->stype;
	out[13] = e->ev_type;
	out[20] = (e->ev_type == 0x6f) ? 0xc0 : 0x00; /* discrete vs analog unsigned */
	out[21] = e->unit2;
	out[22] = 0x00;
	out[23] = 0x00;
	out[24] = e->m_val;
	out[25] = 0x00;
	out[26] = (uint8_t)(b10 & 0xff);
	out[27] = (uint8_t)((b10 >> 2) & 0xc0);
	out[29] = e->exp_byte;
	out[47] = (uint8_t)(0xc0 | (nlen & 0x1f));
	memcpy(out + 48, e->name, nlen);
	return 48 + nlen;
}

static bool read_hwmon_by_name(const char *drv, const char *attr, int *val)
{
	char path[128];
	for (int i = 0; i < 6; i++) {
		snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/name", i);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;
		char name[64] = {0};
		if (fgets(name, sizeof(name), f)) {
			size_t l = strlen(name);
			while (l > 0 && (name[l - 1] == '\n' || name[l - 1] == '\r'))
				name[--l] = '\0';
		}
		fclose(f);
		if (strstr(name, drv)) {
			snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/%s", i, attr);
			if (read_int_file(path, val))
				return true;
		}
	}
	return false;
}

static uint8_t clamp_u8(int val)
{
	if (val < 0)
		return 0;
	if (val > 255)
		return 255;
	return (uint8_t)val;
}

static void get_sensor_reading(uint8_t snum, uint8_t *raw, uint8_t *flags, uint8_t *ev1)
{
	int v = 0;
	*raw = 0;
	*flags = 0xe0; /* scanning enabled, reading unavailable */
	*ev1 = 0x00;

	if (!chassis_is_on())
		return;

	if (snum == 0x01 && read_hwmon_by_name("nct6776", "temp2_input", &v)) {
		*raw = clamp_u8(v / 1000);
		*flags = 0xc0;
	} else if (snum == 0x02 && read_hwmon_by_name("nct6776", "temp1_input", &v)) {
		*raw = clamp_u8(v / 1000);
		*flags = 0xc0;
	} else if (snum == 0x03 &&
		   ((read_hwmon_by_name("peci_cputemp", "temp1_input", &v) && v > 0 && v < 125000) ||
		    (read_hwmon_by_name("nct6776", "temp7_input", &v) && v > 0 && v < 125000))) {
		*raw = clamp_u8(v / 1000);
		*flags = 0xc0;
	} else if (snum == 0x10 && read_hwmon_by_name("nct6776", "fan3_input", &v)) {
		*raw = clamp_u8(v / 100);
		*flags = 0xc0;
	} else if (snum == 0x11 && read_hwmon_by_name("nct6776", "fan1_input", &v)) {
		*raw = clamp_u8(v / 100);
		*flags = 0xc0;
	} else if (snum == 0x12 && read_hwmon_by_name("nct6776", "fan4_input", &v)) {
		*raw = clamp_u8(v / 100);
		*flags = 0xc0;
	} else if (snum == 0x13 && read_hwmon_by_name("nct6776", "fan5_input", &v)) {
		*raw = clamp_u8(v / 100);
		*flags = 0xc0;
	} else if (snum == 0x14 && read_hwmon_by_name("nct6776", "fan2_input", &v)) {
		*raw = clamp_u8(v / 100);
		*flags = 0xc0;
	} else if (snum == 0x21 && read_hwmon_by_name("nct6776", "in0_input", &v)) {
		*raw = clamp_u8((v + 4) / 8);
		*flags = 0xc0;
	} else if (snum == 0x22 && read_hwmon_by_name("nct6776", "in1_input", &v)) {
		/* +12V: raw in1_input (mV) * 6.625 / 53 mV = v / 8 */
		*raw = clamp_u8((v + 4) / 8);
		*flags = 0xc0;
	} else if (snum == 0x23 && read_hwmon_by_name("nct6776", "in3_input", &v)) {
		*raw = clamp_u8((v + 8) / 16);
		*flags = 0xc0;
	} else if (snum == 0x24 && read_hwmon_by_name("nct6776", "in4_input", &v)) {
		*raw = clamp_u8((v + 4) / 8);
		*flags = 0xc0;
	} else if (snum == 0x25 && read_hwmon_by_name("nct6776", "in5_input", &v)) {
		*raw = clamp_u8((v + 4) / 8);
		*flags = 0xc0;
	} else if (snum == 0x26 && read_hwmon_by_name("nct6776", "in6_input", &v)) {
		/* -12V: SDR M=194, B=-476, R=-3, Be=2; 24.25 * (v/1000) - 47.6 == (194 * raw - 47600) / 1000 -> raw = v / 8 */
		*raw = clamp_u8((v + 4) / 8);
		*flags = 0xc0;
	} else if (snum == 0x27 && read_hwmon_by_name("nct6776", "in2_input", &v)) {
		*raw = clamp_u8((v + 8) / 16);
		*flags = 0xc0;
	} else if (snum == 0x4f && read_hwmon_by_name("nct6776", "in7_input", &v)) {
		*raw = clamp_u8((v + 8) / 16);
		*flags = 0xc0;
	} else if (snum == 0x50 && read_hwmon_by_name("nct6776", "in8_input", &v)) {
		*raw = clamp_u8((v + 8) / 16);
		*flags = 0xc0;
	} else if (snum == 0x51 && read_hwmon_by_name("nct6776", "intrusion0_alarm", &v)) {
		*raw = 0;
		*flags = 0xc0;
		*ev1 = (v != 0) ? 0x01 : 0x00;
	}
}

/* --- Session State --- */
struct ipmi_session {
	bool active;
	uint32_t temp_sid;
	uint32_t sid;
	uint32_t seq;
	uint8_t auth_type;
	uint8_t priv;
	uint8_t challenge[16];
};

static uint8_t ipmi_csum(const uint8_t *d, size_t len)
{
	uint8_t s = 0;
	for (size_t i = 0; i < len; i++)
		s = (uint8_t)(s + d[i]);
	return (uint8_t)(0 - s);
}

static size_t handle_ipmi_cmd(struct ipmi_cfg *cfg, struct ipmi_session *sess,
			      uint8_t req_auth, uint32_t req_sid,
			      uint8_t netfn, uint8_t cmd,
			      const uint8_t *data, size_t dlen,
			      uint8_t *rsp, bool *skip_rsp)
{
	*skip_rsp = false;
	rsp[0] = 0x00; /* Completion Code OK */
	size_t rlen = 1;

	if (netfn == 0x06) { /* Application */
		switch (cmd) {
		case 0x01: /* Get Device ID */
			rsp[1] = 0x20; /* Device ID */
			rsp[2] = 0x01; /* Device Rev */
			rsp[3] = 0x01; /* FW Rev major */
			rsp[4] = 0x00; /* FW Rev minor */
			rsp[5] = 0x51; /* IPMI 1.5 */
			rsp[6] = 0xbf; /* Additional Device Support */
			rsp[7] = 0x7c; rsp[8] = 0x2a; rsp[9] = 0x00; /* Supermicro IANA 10876 */
			rsp[10] = 0x24; rsp[11] = 0x06; /* X9SCM-F 0x0624 */
			rsp[12] = 0x00; rsp[13] = 0x00; rsp[14] = 0x00;
			rsp[15] = 0x00;
			rlen = 16;
			break;
		case 0x02: /* Cold Reset */
			if (chassis_is_on()) {
				rsp[0] = 0xd5; /* Refused while host ON (C204 PCH SERR+ guard) */
				rlen = 1;
				break;
			}
			if (fork() == 0) {
				sleep(1);
				execl("/bin/sh", "sh", "-c", "sync && reboot", (char *)NULL);
				_exit(127);
			}
			rlen = 1;
			break;
		case 0x04: /* Get Self Test Results */
			rsp[1] = 0x55; /* No error, all self tests passed */
			rsp[2] = 0x00;
			rlen = 3;
			break;
		case 0x2e: /* Set BMC Global Enables */
			if (dlen < 1) {
				rsp[0] = 0xc7;
				break;
			}
			bmc_global_enables = data[0];
			rlen = 1;
			break;
		case 0x2f: /* Get BMC Global Enables */
			rsp[1] = bmc_global_enables;
			rlen = 2;
			break;
		case 0x30: /* Clear Message Flags */
			rlen = 1;
			break;
		case 0x31: /* Get Message Flags */
			rsp[1] = 0x00;
			rlen = 2;
			break;
		case 0x35: /* Read Event Message Buffer */
			rsp[0] = 0x80; /* Data not available */
			rlen = 1;
			break;
		case 0x38: /* Get Channel Auth Capabilities */
			rsp[1] = 0x01; /* Channel 1 (LAN) */
			rsp[2] = 0x15; /* NONE(0) | MD5(2) | PASSWORD(4) */
			rsp[3] = 0x04; /* Non-null user names enabled */
			rsp[4] = 0x00;
			rsp[5] = 0x00; rsp[6] = 0x00; rsp[7] = 0x00;
			rsp[8] = 0x00;
			rlen = 9;
			break;
		case 0x39: { /* Get Session Challenge */
			if (dlen < 17) {
				rsp[0] = 0xc7;
				break;
			}
			char uname[17];
			memcpy(uname, data + 1, 16);
			uname[16] = '\0';
			if (uname[0] != '\0' && strcmp(uname, cfg->user) != 0) {
				rsp[0] = 0x81; /* Invalid user name */
				break;
			}
			sess->temp_sid = 0x4e420001U ^ (uint32_t)time(NULL);
			for (int i = 0; i < 16; i++)
				sess->challenge[i] = (uint8_t)(0xa0 + i);
			memcpy(rsp + 1, &sess->temp_sid, 4);
			memcpy(rsp + 5, sess->challenge, 16);
			rlen = 21;
			break;
		}
		case 0x3a: { /* Activate Session */
			if (dlen < 22) {
				rsp[0] = 0xc7;
				break;
			}
			uint8_t act_auth = data[0];
			uint8_t act_priv = data[1];
			if (req_sid != sess->temp_sid || req_sid == 0) {
				rsp[0] = 0x87;
				break;
			}
			sess->active = true;
			sess->auth_type = act_auth;
			sess->priv = act_priv;
			sess->sid = (sess->temp_sid ^ 0x10203040U);
			if (sess->sid == 0)
				sess->sid = 0x12345678U;
			sess->seq = 1;
			rsp[1] = act_auth;
			memcpy(rsp + 2, &sess->sid, 4);
			memcpy(rsp + 6, &sess->seq, 4);
			rsp[10] = 0x04; /* Admin max priv */
			rlen = 11;
			(void)req_auth;
			break;
		}
		case 0x3b: /* Set Session Privilege Level */
			rsp[1] = (dlen >= 1 && data[0] > 0) ? data[0] : 0x04;
			rlen = 2;
			break;
		case 0x3c: /* Close Session */
			sess->active = false;
			rlen = 1;
			break;
		default:
			rsp[0] = 0xc1;
			break;
		}
	} else if (netfn == 0x00) { /* Chassis */
		switch (cmd) {
		case 0x00: /* Get Chassis Capabilities */
			rsp[1] = 0x00;
			rsp[2] = 0x20; rsp[3] = 0x20; rsp[4] = 0x20; rsp[5] = 0x20;
			rlen = 6;
			break;
		case 0x01: /* Get Chassis Status */
			rsp[1] = (chassis_is_on() ? 0x01U : 0x00U) | chassis_policy_bits();
			rsp[2] = 0x00;
			rsp[3] = 0x40; /* Identify supported */
			rlen = 4;
			break;
		case 0x06: { /* Set Power Restore Policy */
			if (dlen < 1) {
				rsp[0] = 0xc7;
				break;
			}
			const char *parg = NULL;
			switch (data[0] & 0x07) {
			case 0: parg = "bmc-power policy always-off >/dev/null 2>&1"; break;
			case 1: parg = "bmc-power policy restore >/dev/null 2>&1"; break;
			case 2: parg = "bmc-power policy always-on >/dev/null 2>&1"; break;
			case 3: break; /* no change (query supported policies) */
			default: rsp[0] = 0xcc; break;
			}
			if (rsp[0] == 0x00) {
				if (parg) {
					char out[64];
					run_cmd_capture(parg, out, sizeof(out));
				}
				rsp[1] = 0x07; /* always-on | restore | always-off supported */
				rlen = 2;
			}
			break;
		}
		case 0x02: { /* Chassis Control */
			if (dlen < 1) {
				rsp[0] = 0xc7;
				break;
			}
			const char *arg = NULL;
			switch (data[0] & 0x0f) {
			case 0: arg = "bmc-power off >/dev/null 2>&1"; break;
			case 1: arg = "bmc-power on >/dev/null 2>&1"; break;
			case 2: arg = "bmc-power cycle >/dev/null 2>&1"; break;
			case 3: arg = "bmc-power reset >/dev/null 2>&1"; break;
			case 4: arg = "bmc-power nmi >/dev/null 2>&1"; break;
			case 5: arg = "bmc-power soft-off >/dev/null 2>&1"; break;
			default: rsp[0] = 0xcc; break;
			}
			if (arg) {
				char out[64];
				run_cmd_capture(arg, out, sizeof(out));
			}
			rlen = 1;
			break;
		}
		case 0x04: { /* Chassis Identify */
			char out[64];
			if (dlen >= 1 && data[0] == 0)
				run_cmd_capture("bmc-power uid-off >/dev/null 2>&1", out, sizeof(out));
			else
				run_cmd_capture("bmc-power uid-blink >/dev/null 2>&1", out, sizeof(out));
			rlen = 1;
			break;
		}
		default:
			rsp[0] = 0xc1;
			break;
		}
	} else if (netfn == 0x04) { /* Sensor/Event */
		if (cmd == 0x2d && dlen >= 1) { /* Get Sensor Reading */
			uint8_t raw = 0, flags = 0xe0, ev1 = 0x00;
			get_sensor_reading(data[0], &raw, &flags, &ev1);
			rsp[1] = raw;
			rsp[2] = flags;
			rsp[3] = ev1;
			rsp[4] = 0x00;
			rlen = 5;
		} else {
			rsp[0] = 0xc1;
		}
	} else if (netfn == 0x0a) { /* Storage */
		switch (cmd) {
		case 0x10: /* Get FRU Inventory Area Info */
			if (dlen < 1 || data[0] != 0) {
				rsp[0] = 0xcb;
				break;
			}
			rsp[1] = (uint8_t)(fru_len & 0xff);
			rsp[2] = (uint8_t)(fru_len >> 8);
			rsp[3] = 0x00; /* Byte access */
			rlen = 4;
			break;
		case 0x11: { /* Read FRU Data */
			if (dlen < 4 || data[0] != 0) {
				rsp[0] = 0xcb;
				break;
			}
			uint16_t foff = (uint16_t)(data[1] | (data[2] << 8));
			uint8_t fcnt = data[3];
			if (foff >= fru_len) {
				rsp[0] = 0xc9;
				break;
			}
			size_t avail = fru_len - foff;
			if (fcnt < avail)
				avail = fcnt;
			if (avail > 32)
				avail = 32;
			rsp[1] = (uint8_t)avail;
			memcpy(rsp + 2, fru_buf + foff, avail);
			rlen = 2 + avail;
			break;
		}
		case 0x20: { /* Get SDR Repository Info */
			uint16_t cnt = (uint16_t)NUM_SDRS;
			rsp[1] = 0x51;
			rsp[2] = (uint8_t)(cnt & 0xff);
			rsp[3] = (uint8_t)(cnt >> 8);
			rsp[4] = 0x00; rsp[5] = 0x10;
			memset(rsp + 6, 0, 9);
			rlen = 15;
			break;
		}
		case 0x22: /* Reserve SDR Repository */
			rsp[1] = 0x01;
			rsp[2] = 0x00;
			rlen = 3;
			break;
		case 0x23: { /* Get SDR */
			if (dlen < 6) {
				rsp[0] = 0xc7;
				break;
			}
			uint16_t req_id = (uint16_t)(data[2] | (data[3] << 8));
			uint8_t off = data[4];
			uint8_t count = data[5];
			size_t idx = 0;
			if (req_id != 0x0000) {
				bool found = false;
				for (size_t i = 0; i < NUM_SDRS; i++) {
					if (sdrs[i].rec_id == req_id) {
						idx = i;
						found = true;
						break;
					}
				}
				if (!found) {
					rsp[0] = 0xcb;
					break;
				}
			}
			uint8_t rec[96];
			size_t rec_len = build_sdr_record(idx, rec);
			uint16_t next_id = (idx + 1 < NUM_SDRS) ? sdrs[idx + 1].rec_id : 0xffffU;
			if (off >= rec_len) {
				rsp[0] = 0xc9;
				break;
			}
			size_t avail = rec_len - off;
			if (count != 0xff && count < avail)
				avail = count;
			if (avail > 64)
				avail = 64;
			rsp[1] = (uint8_t)(next_id & 0xff);
			rsp[2] = (uint8_t)(next_id >> 8);
			memcpy(rsp + 3, rec + off, avail);
			rlen = 3 + avail;
			break;
		}
		case 0x40: /* Get SEL Info */
			memset(rsp + 1, 0, 14);
			rsp[1] = 0x51;
			rlen = 15;
			break;
		default:
			rsp[0] = 0xc1;
			break;
		}
	} else {
		rsp[0] = 0xc1;
	}

	return rlen;
}

int main(void)
{
	signal(SIGTERM, on_sig);
	signal(SIGINT, on_sig);

	struct ipmi_cfg cfg;
	load_cfg(&cfg);
	init_fru_data();
	struct ipmi_session sess = {0};

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		perror("socket");
		return 1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	struct sockaddr_in sa = {
		.sin_family = AF_INET,
		.sin_port = htons(IPMI_PORT),
		.sin_addr.s_addr = htonl(INADDR_ANY),
	};
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("bind");
		close(fd);
		return 1;
	}

	int kcs_fd = open(IPMI_KCS_DEV, O_RDWR | O_NONBLOCK);

	uint8_t rx[512], tx[512];
	while (running) {
		struct pollfd pfds[2];
		nfds_t nfds = 0;

		pfds[nfds].fd = fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		int kcs_idx = -1;
		if (kcs_fd >= 0) {
			kcs_idx = (int)nfds;
			pfds[nfds].fd = kcs_fd;
			pfds[nfds].events = POLLIN;
			nfds++;
		}

		int prc = poll(pfds, nfds, 1000);
		if (prc <= 0)
			continue;

		if (kcs_idx >= 0 && (pfds[kcs_idx].revents & POLLIN)) {
			uint8_t kbuf[256];
			ssize_t kn = read(kcs_fd, kbuf, sizeof(kbuf));
			if (kn >= 2) {
				uint8_t knetfn = (uint8_t)(kbuf[0] >> 2);
				uint8_t klun = (uint8_t)(kbuf[0] & 0x03);
				uint8_t kcmd = kbuf[1];
				uint8_t rsp_payload[160];
				bool skip = false;
				size_t plen = handle_ipmi_cmd(&cfg, &sess, 0, 0,
							      knetfn, kcmd,
							      kbuf + 2, (size_t)(kn - 2),
							      rsp_payload, &skip);
				if (!skip) {
					uint8_t krsp[256];
					krsp[0] = (uint8_t)(((knetfn | 0x01) << 2) | klun);
					krsp[1] = kcmd;
					memcpy(krsp + 2, rsp_payload, plen);
					ssize_t wr;
					do {
						wr = write(kcs_fd, krsp, 2 + plen);
					} while (wr < 0 && errno == EINTR);
				}
			}
		}

		if (!(pfds[0].revents & POLLIN))
			continue;

		struct sockaddr_in cli;
		socklen_t clen = sizeof(cli);
		ssize_t n = recvfrom(fd, rx, sizeof(rx), 0, (struct sockaddr *)&cli, &clen);
		if (n < 4)
			continue;

		/* RMCP v1.0 header check */
		if (rx[0] != 0x06)
			continue;

		/* RMCP ASF Presence Ping -> Pong */
		if (rx[3] == 0x06 && n >= 12 && rx[8] == 0x80) {
			uint8_t pong[28] = {
				0x06, 0x00, 0xff, 0x06,
				0x00, 0x00, 0x11, 0xbe,
				0x40, rx[9], 0x00, 0x10,
				0x00, 0x00, 0x11, 0xbe,
				0x00, 0x00, 0x00, 0x00,
				0x81, 0x00, 0x00, 0x00,
				0x00, 0x00, 0x00, 0x00
			};
			sendto(fd, pong, sizeof(pong), 0, (struct sockaddr *)&cli, clen);
			continue;
		}

		if (rx[3] != 0x07 || n < 14)
			continue;

		uint8_t auth_type = rx[4];
		uint32_t seq, sid;
		memcpy(&seq, rx + 5, 4);
		memcpy(&sid, rx + 9, 4);

		size_t off = 13;
		if (auth_type != 0) {
			if (n < 30)
				continue;
			const uint8_t *rx_auth = rx + 13;
			off = 29;
			size_t mlen_chk = rx[off];
			if (off + 1 + mlen_chk > (size_t)n)
				continue;

			if (auth_type == 2) {
				uint8_t calc[16];
				ipmi_auth_md5(cfg.pw16, sid, rx + off + 1, mlen_chk, seq, calc);
				if (memcmp(calc, rx_auth, 16) != 0)
					continue;
			} else if (auth_type == 4) {
				if (memcmp(cfg.pw16, rx_auth, 16) != 0)
					continue;
			} else {
				continue;
			}
		}

		if (off + 1 >= (size_t)n)
			continue;
		uint8_t msg_len = rx[off++];
		if (msg_len < 7 || off + msg_len > (size_t)n)
			continue;

		const uint8_t *msg = rx + off;
		uint8_t rs_addr = msg[0];
		uint8_t netfn = (uint8_t)(msg[1] >> 2);
		uint8_t rq_addr = msg[3];
		uint8_t rq_seq_lun = msg[4];
		uint8_t cmd = msg[5];
		const uint8_t *data = msg + 6;
		size_t dlen = (size_t)(msg_len - 7);

		uint8_t rsp_payload[160];
		bool skip = false;
		size_t plen = handle_ipmi_cmd(&cfg, &sess, auth_type, sid,
					      netfn, cmd, data, dlen,
					      rsp_payload, &skip);
		if (skip)
			continue;

		uint8_t out_msg[192];
		out_msg[0] = rq_addr;
		out_msg[1] = (uint8_t)(((netfn | 0x01) << 2) | (rq_seq_lun & 0x03));
		out_msg[2] = ipmi_csum(out_msg, 2);
		out_msg[3] = rs_addr;
		out_msg[4] = rq_seq_lun;
		out_msg[5] = cmd;
		memcpy(out_msg + 6, rsp_payload, plen);
		size_t body_end = 6 + plen;
		out_msg[body_end] = ipmi_csum(out_msg + 3, body_end - 3);
		size_t out_mlen = body_end + 1;

		/* Build RMCP + IPMI v1.5 response header */
		uint32_t out_seq = seq;
		uint32_t out_sid = sid;
		if (sess.active && sid == sess.sid)
			out_seq = ++sess.seq;

		tx[0] = 0x06; tx[1] = 0x00; tx[2] = 0xff; tx[3] = 0x07;
		tx[4] = auth_type;
		memcpy(tx + 5, &out_seq, 4);
		memcpy(tx + 9, &out_sid, 4);
		size_t toff = 13;
		if (auth_type == 2) {
			ipmi_auth_md5(cfg.pw16, out_sid, out_msg, out_mlen, out_seq, tx + toff);
			toff += 16;
		} else if (auth_type == 4) {
			memcpy(tx + toff, cfg.pw16, 16);
			toff += 16;
		}
		tx[toff++] = (uint8_t)out_mlen;
		memcpy(tx + toff, out_msg, out_mlen);
		toff += out_mlen;

		sendto(fd, tx, toff, 0, (struct sockaddr *)&cli, clen);
	}

	if (kcs_fd >= 0)
		close(kcs_fd);
	close(fd);
	return 0;
}
