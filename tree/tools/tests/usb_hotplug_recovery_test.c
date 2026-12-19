/*
 * Host-side regression test for the USB hotplug / VBUS recovery path in
 *   tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c
 *
 * Two layers:
 *   1. Source assertions against the real driver file: the recovery state
 *      machine must keep its safety invariants (quiesce guard, no device/PHY
 *      reset, bounded backoff, VBUS force bits preserved, long enough pullup
 *      low phase, state reset on detach/reset).
 *   2. A small executable model of the same recover_tick state machine that
 *      checks backoff, reconnect, and quiesce-mid-pulse behavior.
 *
 * Build/run (from the worktree root):
 *   cc -std=c11 -Wall -Wextra -Werror -O2 \
 *      tree/tools/tests/usb_hotplug_recovery_test.c \
 *      -o /tmp/usb_hotplug_recovery_test && /tmp/usb_hotplug_recovery_test
 *
 * Optional argv[1] overrides the driver source path.
 */
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRIVER_DEFAULT "tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c"

static int failures;
static int checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fputc('\n', stderr); \
	} \
} while (0)

static char *
read_file(const char *path, size_t *lenp)
{
	FILE *f = fopen(path, "rb");
	char *buf;
	long n;

	if (f == NULL) {
		fprintf(stderr, "cannot open %s\n", path);
		return NULL;
	}
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return NULL;
	}
	n = ftell(f);
	if (n < 0) {
		fclose(f);
		return NULL;
	}
	rewind(f);
	buf = malloc((size_t)n + 1u);
	if (buf == NULL) {
		fclose(f);
		return NULL;
	}
	if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
		free(buf);
		fclose(f);
		return NULL;
	}
	buf[n] = '\0';
	fclose(f);
	if (lenp != NULL) {
		*lenp = (size_t)n;
	}
	return buf;
}

/* Return a pointer to the body of a top-level "name(...)" function, or NULL. */
static const char *
function_body(const char *src, const char *name, size_t *lenp)
{
	char pat[160];
	const char *p;
	const char *brace;

	snprintf(pat, sizeof(pat), "\n%s(", name);
	p = strstr(src, pat);
	if (p == NULL) {
		return NULL;
	}
	/* Skip the parameter list, then take the opening brace of the body. */
	brace = strchr(p, '{');
	if (brace == NULL) {
		return NULL;
	}
	{
		const char *semi = strchr(p, ';');
		if (semi != NULL && semi < brace) {
			return NULL;    /* a declaration, not a definition */
		}
	}
	p = brace;
	{
		const char *start = p;
		int depth = 0;
		int in_str = 0;
		int in_chr = 0;
		int esc = 0;
		int line_comment = 0;
		int block_comment = 0;

		for (; *p != '\0'; p++) {
			char c = *p;

			if (line_comment) {
				if (c == '\n') line_comment = 0;
				continue;
			}
			if (block_comment) {
				if (c == '*' && p[1] == '/') { block_comment = 0; p++; }
				continue;
			}
			if (in_str) {
				if (esc) esc = 0;
				else if (c == '\\') esc = 1;
				else if (c == '"') in_str = 0;
				continue;
			}
			if (in_chr) {
				if (esc) esc = 0;
				else if (c == '\\') esc = 1;
				else if (c == '\'') in_chr = 0;
				continue;
			}
			if (c == '/' && p[1] == '/') { line_comment = 1; p++; continue; }
			if (c == '/' && p[1] == '*') { block_comment = 1; p++; continue; }
			if (c == '"') { in_str = 1; continue; }
			if (c == '\'') { in_chr = 1; continue; }
			if (c == '{') depth++;
			else if (c == '}') {
				depth--;
				if (depth == 0) {
					*lenp = (size_t)(p - start + 1);
					return start;
				}
			}
		}
	}
	return NULL;
}

static bool
body_has(const char *src, const char *name, const char *needle)
{
	size_t len = 0;
	const char *body = function_body(src, name, &len);
	char *copy;
	bool found;

	if (body == NULL) {
		return false;
	}
	copy = malloc(len + 1u);
	if (copy == NULL) {
		return false;
	}
	memcpy(copy, body, len);
	copy[len] = '\0';
	found = strstr(copy, needle) != NULL;
	free(copy);
	return found;
}

static bool
body_has_in_order(const char *src, const char *name,
    const char *first, const char *second)
{
	size_t len = 0;
	const char *body = function_body(src, name, &len);
	char *copy;
	bool ok;

	if (body == NULL) {
		return false;
	}
	copy = malloc(len + 1u);
	if (copy == NULL) {
		return false;
	}
	memcpy(copy, body, len);
	copy[len] = '\0';
	{
		const char *a = strstr(copy, first);
		const char *b = strstr(copy, second);
		ok = a != NULL && b != NULL && a < b;
	}
	free(copy);
	return ok;
}

static long
parse_define_u(const char *src, const char *name)
{
	char pat[160];
	const char *p;
	char *end;

	snprintf(pat, sizeof(pat), "#define %s", name);
	p = strstr(src, pat);
	if (p == NULL) {
		return -1;
	}
	p += strlen(pat);
	while (*p == ' ' || *p == '\t') p++;
	if (!isdigit((unsigned char)*p)) {
		return -1;
	}
	return strtol(p, &end, 0);
}

/* ---- static source assertions ---- */

static void
test_source_static(const char *src)
{
	size_t len = 0;
	long pulldown = parse_define_u(src, "USB_HOTPLUG_PULLDOWN_US");
	long bmin = parse_define_u(src, "USB_HOTPLUG_BACKOFF_MIN_MS");
	long bmax = parse_define_u(src, "USB_HOTPLUG_BACKOFF_MAX_MS");
	long grace = parse_define_u(src, "USB_HOTPLUG_PROBE_GRACE_MS");
	long silent = parse_define_u(src, "USB_HOTPLUG_SILENT_MS");
	const char *f;

	/* Legacy unbounded 2us pulse and its globals must be gone. */
	CHECK(strstr(src, "usb_disconnected") == NULL,
	    "legacy usb_disconnected flag still present");
	CHECK(strstr(src, "usb_reconnect_at") == NULL,
	    "legacy usb_reconnect_at still present");
	CHECK(strstr(src, "delay(2);\n\t\t\t\tmac_set(U3D_POWER_MANAGEMENT") == NULL,
	    "legacy 2us SOFT_CONN pulse still present");

	/* Tunables exist and are sane. */
	CHECK(pulldown >= 10000,
	    "USB_HOTPLUG_PULLDOWN_US (%ld) must be >= 10 ms", pulldown);
	CHECK(bmin > 0 && bmax >= bmin,
	    "backoff bounds invalid min=%ld max=%ld", bmin, bmax);
	CHECK(grace > 0, "probe grace must be positive");
	CHECK(bmax <= 5000,
	    "backoff max (%ld ms) should stay <= 5 s", bmax);
	CHECK(silent > 0 && silent <= 2000,
	    "silent disconnect timeout (%ld ms) must be in (0, 2 s]", silent);

	/* State machine is explicit and initialized. */
	CHECK(strstr(src, "enum usb_hotplug_state") != NULL,
	    "usb_hotplug_state enum missing");
	CHECK(strstr(src, "USB_HOTPLUG_DISCONNECTED") != NULL &&
	    strstr(src, "USB_HOTPLUG_QUIESCED") != NULL &&
	    strstr(src, "USB_HOTPLUG_CONNECTED") != NULL &&
	    strstr(src, "USB_HOTPLUG_WAITING") != NULL,
	    "hotplug states missing");
	CHECK(strstr(src, "usb_hotplug_init();") != NULL,
	    "usb_hotplug_init() not called");
	/* Init must run before the watch window and preserve state seen there. */
	{
		size_t tlen = 0;
		const char *tb = function_body(src, "usb_thread", &tlen);
		CHECK(tb != NULL, "usb_thread body not found (init order)");
		if (tb != NULL) {
			char *copy = malloc(tlen + 1u);
			if (copy != NULL) {
				const char *init_at, *watch_at;
				memcpy(copy, tb, tlen);
				copy[tlen] = '\0';
				init_at = strstr(copy, "usb_hotplug_init();");
				watch_at = strstr(copy, "usb_watch_events();");
				CHECK(init_at != NULL && watch_at != NULL &&
				    init_at < watch_at,
				    "usb_hotplug_init() must precede usb_watch_events()");
				free(copy);
			}
		}
	}
	CHECK(body_has(src, "usb_hotplug_init", "USB_HOTPLUG_QUIESCED") &&
	    body_has(src, "usb_hotplug_init",
	    "usb_hotplug_state != USB_HOTPLUG_WAITING"),
	    "usb_hotplug_init must preserve an already-active state");

	/* Recover tick safety. */
	CHECK(body_has(src, "usb_hotplug_recover_tick", "usb_port_enter()") &&
	    body_has(src, "usb_port_enter", "if (usb_quiesced)"),
	    "recover_tick must check usb_quiesced via usb_port_enter");
	CHECK(body_has(src, "usb_hotplug_recover_tick", "USB_HOTPLUG_PULLDOWN_US"),
	    "recover_tick must use the >=10ms pulldown");
	CHECK(body_has(src, "usb_hotplug_recover_tick",
	    "if (!usb_quiesced)"),
	    "recover_tick must re-check quiesce after pulldown");
	CHECK(body_has(src, "usb_hotplug_recover_tick",
	    "MISC_VBUS_FRC_EN | MISC_VBUS_ON"),
	    "recover_tick must re-assert VBUS force bits");
	CHECK(body_has(src, "usb_hotplug_recover_tick", "USB_HOTPLUG_BACKOFF_MAX_MS"),
	    "recover_tick must clamp backoff to max");
	/* CONNECTED silent-disconnect detector: read-only, conservative, guarded. */
	CHECK(body_has(src, "usb_hotplug_recover_tick",
	    "mac_rd(U3D_USB20_OPSTATE)") &&
	    body_has(src, "usb_hotplug_recover_tick", "USB_HOTPLUG_SILENT_MS") &&
	    body_has(src, "usb_hotplug_recover_tick",
	    "usb_hotplug_enter_disconnected();"),
	    "recover_tick must implement CONNECTED silent-disconnect detection");
	CHECK(body_has(src, "usb_hotplug_recover_tick", "usb_configured = false;") &&
	    body_has_in_order(src, "usb_hotplug_recover_tick",
	    "usb_configured = false;", "usb_hotplug_enter_disconnected();"),
	    "silent disconnect must clear usb_configured before arming recovery");
	CHECK(body_has(src, "usb_hotplug_enter_disconnected", "if (usb_quiesced") &&
	    body_has(src, "usb_hotplug_enter_disconnected", "USB_HOTPLUG_QUIESCED"),
	    "enter_disconnected must not overwrite quiesced state");
	CHECK(body_has(src, "usb_hotplug_recover_tick",
	    "(intr & SOF_INTR) != 0u") ||
	    body_has(src, "usb_hotplug_recover_tick", "usb_hotplug_sof_seen"),
	    "silent detection must require no SOF activity");
	/* Port access serialised against quiesce on worker and quiesce sides. */
	CHECK(body_has(src, "usb_port_enter", "dsb sy") &&
	    body_has(src, "usb_port_leave", "dsb sy") &&
	    body_has(src, "usb_port_enter", "usb_quiesced"),
	    "usb_port_enter/leave must provide a barrier handshake");
	CHECK(body_has(src, "usb_hotplug_recover_tick", "usb_port_enter()") &&
	    body_has(src, "usb_hotplug_recover_tick", "usb_port_leave();") &&
	    body_has(src, "usb_service_once", "usb_port_enter()") &&
	    body_has(src, "usb_service_once", "usb_port_leave();"),
	    "service_once/recover_tick must bracket port access with enter/leave");
	CHECK(body_has_in_order(src, "usb_watch_events", "usb_port_enter()",
	    "mac_wr(U3D_COMMON_USB_INTR_ENABLE") &&
	    body_has_in_order(src, "usb_watch_events", "usb_port_enter()",
	    "mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN") &&
	    body_has(src, "usb_watch_events", "if (usb_quiesced)") &&
	    body_has(src, "usb_watch_events", "break;"),
	    "usb_watch_events writes must be guarded and loop must stop on quiesce");
	/* Destructive resets are fatal on this board: never inside recovery. */
	{
		static const char *const forbidden[] = {
			"USB_DEVICE_RESET", "USB_PORT_CYCLE", "USB_IP_SW_RESET",
			"usb_take_over", "usb_full_reset_state", "SSUSB_DEV_SW_RST",
			"mac_wr(U3D_DEVICE_CONF", "mac_wr(", "phy_wr(", "usb_probe(",
		};
		size_t i;

		for (i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); i++) {
			CHECK(!body_has(src, "usb_hotplug_recover_tick", forbidden[i]),
			    "recover_tick must not call destructive %s", forbidden[i]);
		}
	}

	/* Interrupt paths: detach/reset reset protocol state and drive hotplug state. */
	CHECK(body_has(src, "usb_service_once", "intr & DISCONN_INTR") &&
	    body_has(src, "usb_service_once", "usb_full_reset_state();"),
	    "DISCONN path must call usb_full_reset_state()");
	CHECK(body_has(src, "usb_service_once", "usb_hotplug_enter_disconnected();"),
	    "DISCONN path must arm recovery");
	CHECK(body_has(src, "usb_service_once", "usb_hotplug_note_connected(\"bus reset\")"),
	    "RESET path must mark connected");
	CHECK(body_has(src, "usb_service_once",
	    "(intr & (DISCONN_INTR | RESET_INTR)) == 0u"),
	    "SOF must not override a simultaneous DISCONN/RESET");
	CHECK(body_has(src, "usb_service_once", "usb_hotplug_note_vbus_attach();"),
	    "CONN path must give the host a grace window");
	/* bool return must be defined on every path, not fall off the end. */
	CHECK(strstr(src, "static bool\nusb_service_once(") != NULL &&
	    body_has(src, "usb_service_once", "return worked;") &&
	    strstr(src, "Trial804e: usb_service_once() returns void.") == NULL,
	    "usb_service_once must return a defined bool and stale comment must be gone");
	CHECK(body_has(src, "usb_service_once", "return false;"),
	    "usb_service_once must bail out when quiesced");

	/* Thread loop. */
	f = strstr(src, "usb_hotplug_recover_tick(mach_absolute_time());");
	CHECK(f != NULL, "usb_thread must call usb_hotplug_recover_tick");
	CHECK(body_has(src, "usb_thread", "if (usb_quiesced)"),
	    "usb_thread must park when quiesced");
	/* The thread must not touch SOFT_CONN outside the guarded recover tick. */
	{
		size_t tlen = 0;
		const char *tb = function_body(src, "usb_thread", &tlen);
		CHECK(tb != NULL, "usb_thread body not found");
		if (tb != NULL) {
			char *copy = malloc(tlen + 1u);
			if (copy != NULL) {
				memcpy(copy, tb, tlen);
				copy[tlen] = '\0';
				CHECK(strstr(copy, "mac_clear(U3D_POWER_MANAGEMENT, SOFT_CONN") == NULL &&
				    strstr(copy, "mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN") == NULL,
				    "usb_thread must not write SOFT_CONN directly");
				free(copy);
			}
		}
	}

	/* Quiesce must win any race with an in-flight pullup pulse. */
	CHECK(body_has(src, "hakios_mt6895_usb_quiesce", "usb_quiesced = true;"),
	    "quiesce must set usb_quiesced");
	CHECK(body_has(src, "hakios_mt6895_usb_quiesce", "USB_HOTPLUG_QUIESCED"),
	    "quiesce must set USB_HOTPLUG_QUIESCED");
	CHECK(body_has(src, "hakios_mt6895_usb_quiesce",
	    "delay(USB_HOTPLUG_PULLDOWN_US + 5000u)"),
	    "quiesce must wait out the longest recovery pulse");
	CHECK(body_has(src, "hakios_mt6895_usb_quiesce",
	    "while (usb_thread_busy)") &&
	    !body_has(src, "hakios_mt6895_usb_quiesce", "waited_us") &&
	    body_has_in_order(src, "hakios_mt6895_usb_quiesce",
	    "while (usb_thread_busy)", "usb_hotplug_state = USB_HOTPLUG_QUIESCED;"),
	    "quiesce must wait unbounded for worker then publish QUIESCED");

	/* Telemetry exposes state for on-device verification. */
	CHECK(strstr(src, "hotplug(state=%u retries=%u)") != NULL,
	    "sysctl telemetry should expose hotplug state");
	(void)len;
}

/* ---- behavioral model of the recovery state machine ---- */

enum model_state {
	M_WAITING = 0,
	M_CONNECTED = 1,
	M_DISCONNECTED = 2,
	M_QUIESCED = 3,
};

struct model {
	enum model_state state;
	uint32_t attempts;
	uint32_t backoff_ms;
	uint64_t next_at_ms;
	uint64_t now_ms;
	bool soft_conn;
	bool vbus_forced;
	bool quiesced;
	bool quiesce_mid_pulse;
	unsigned pulses;
	uint64_t last_low_start;
	uint64_t last_low_dur;
	bool opstate_live;
	bool sof_activity;
	bool sof_seen;
	bool configured;
	uint64_t silent_since_ms;
};

struct params {
	uint32_t pulldown_us;
	uint32_t bmin_ms;
	uint32_t bmax_ms;
	uint32_t grace_ms;
	uint32_t silent_ms;
};

static void
model_tick(struct model *m, const struct params *p)
{
	uint32_t backoff;

	if (m->quiesced) {
		m->state = M_QUIESCED;
		m->next_at_ms = 0;
		return;
	}
	if (m->state == M_QUIESCED) {
		return;
	}
	/* Mirror of recover_tick()'s usb_configured override at the top. */
	if (m->configured && m->state != M_CONNECTED) {
		m->attempts = 0;
		m->backoff_ms = p->bmin_ms;
		m->next_at_ms = 0;
		m->silent_since_ms = 0;
		m->sof_seen = false;
		m->opstate_live = true;
		m->state = M_CONNECTED;
	}
	if (m->state == M_CONNECTED) {
		if (p->silent_ms == 0u) {
			return;
		}
		if (m->opstate_live || m->sof_seen) {
			m->sof_seen = false;
			m->silent_since_ms = 0;
		} else if (m->silent_since_ms == 0) {
			m->silent_since_ms = m->now_ms;
		} else if (m->now_ms - m->silent_since_ms >= p->silent_ms) {
			/* Mirror driver: clear configured so next tick's override
			 * cannot revive the silently detached link. */
			m->configured = false;
			m->silent_since_ms = 0;
			m->state = M_DISCONNECTED;
			m->attempts = 0;
			m->backoff_ms = p->bmin_ms;
			m->next_at_ms = m->now_ms;
		}
		return;
	}
	if (m->now_ms < m->next_at_ms) {
		return;
	}
	if (!m->vbus_forced) {
		m->vbus_forced = true;
	}
	m->last_low_start = m->now_ms;
	m->soft_conn = false;
	/* delay(pulldown_us) passes */
	m->now_ms += (p->pulldown_us + 999u) / 1000u;
	m->last_low_dur = m->now_ms - m->last_low_start;
	if (m->quiesce_mid_pulse) {
		m->quiesced = true;
		m->quiesce_mid_pulse = false;
	}
	if (!m->quiesced) {
		m->soft_conn = true;
	}
	m->pulses++;
	m->attempts++;
	backoff = m->backoff_ms;
	m->next_at_ms = m->now_ms + backoff;
	if (backoff < p->bmax_ms) {
		backoff *= 2u;
		if (backoff > p->bmax_ms) {
			backoff = p->bmax_ms;
		}
	}
	m->backoff_ms = backoff;
}

static void
model_init(struct model *m, const struct params *p)
{
	memset(m, 0, sizeof(*m));
	m->state = M_WAITING;
	m->backoff_ms = p->bmin_ms;
	m->next_at_ms = p->grace_ms;
	m->soft_conn = true;
	m->vbus_forced = true;
}

static void
model_init_preserve(struct model *m, const struct params *p)
{
	/* Mirrors usb_hotplug_init(): idempotent, keeps active state. */
	if (m->quiesced || m->state == M_QUIESCED) {
		return;
	}
	if (m->state != M_WAITING || m->next_at_ms != 0) {
		return;
	}
	m->silent_since_ms = 0;
	m->next_at_ms = p->grace_ms;
}

static void
model_connected(struct model *m, const struct params *p)
{
	if (m->state == M_QUIESCED || m->quiesced) {
		return;
	}
	m->attempts = 0;
	m->backoff_ms = p->bmin_ms;
	m->next_at_ms = 0;
	m->silent_since_ms = 0;
	m->sof_seen = false;
	m->opstate_live = true;
	m->state = M_CONNECTED;
}

static void
model_disconnected(struct model *m, const struct params *p)
{
	m->configured = false;
	m->state = M_DISCONNECTED;
	m->attempts = 0;
	m->backoff_ms = p->bmin_ms;
	m->next_at_ms = m->now_ms;
}

static void
test_model(const struct params *p)
{
	struct model m;
	uint32_t expected[6];
	unsigned i;

	/* 1. Initial grace: no pulse before PROBE_GRACE, pulse after. */
	model_init(&m, p);
	model_tick(&m, p);
	CHECK(m.pulses == 0, "model: pulsed before initial grace");
	m.now_ms = p->grace_ms;
	model_tick(&m, p);
	CHECK(m.pulses == 1, "model: missing first probe pulse");
	CHECK(m.last_low_dur * 1000u >= p->pulldown_us,
	    "model: pullup low phase shorter than pulldown");
	CHECK(m.soft_conn, "model: pullup not restored after pulse");
	CHECK(m.vbus_forced, "model: VBUS force missing");

	/* 2. Disconnect probes immediately, then backoff doubles and clamps. */
	m.now_ms = 10000;
	model_disconnected(&m, p);
	m.pulses = 0;
	expected[0] = p->bmin_ms;
	expected[1] = p->bmin_ms * 2u;
	if (expected[1] > p->bmax_ms) expected[1] = p->bmax_ms;
	expected[2] = expected[1] * 2u;
	if (expected[2] > p->bmax_ms) expected[2] = p->bmax_ms;
	expected[3] = p->bmax_ms;
	expected[4] = p->bmax_ms;
	expected[5] = p->bmax_ms;
	for (i = 0; i < 6u; i++) {
		uint64_t due;
		if (i > 0) {
			due = m.next_at_ms;
			model_tick(&m, p);       /* before due: no-op */
			CHECK(m.pulses == i, "model: premature pulse at step %u", i);
			m.now_ms = due;
		}
		model_tick(&m, p);
		CHECK(m.pulses == i + 1u, "model: expected pulse at step %u", i);
		CHECK(m.next_at_ms == m.now_ms + expected[i],
		    "model: backoff step %u got %llu want %u", i,
		    (unsigned long long)(m.next_at_ms - m.now_ms), expected[i]);
	}

	/* 3. Reconnect stops probing and resets attempts. */
	m.configured = true;
	model_connected(&m, p);
	CHECK(m.state == M_CONNECTED && m.attempts == 0,
	    "model: reconnect did not reset state");
	{
		unsigned before = m.pulses;
		m.now_ms += 10000;
		model_tick(&m, p);
		CHECK(m.pulses == before, "model: pulsed while connected");
	}

	/* 3b. Init after connect must preserve CONNECTED. */
	model_init_preserve(&m, p);
	CHECK(m.state == M_CONNECTED, "model: init reset a live connection");

	/* 3c. CONNECTED silent disconnect: live opstate/SOF keeps it; sustained
	 * opstate==0 with no SOF transitions to DISCONNECTED without pulsing in
	 * the same tick. */
	{
		unsigned pulses = m.pulses;
		m.now_ms += 5000;
		m.opstate_live = true;
		model_tick(&m, p);
		CHECK(m.state == M_CONNECTED,
		    "model: live opstate falsely detected as silent detach");
		m.opstate_live = false;
		m.now_ms += 100;
		model_tick(&m, p);       /* starts silent window */
		CHECK(m.state == M_CONNECTED, "model: detached before silent timeout");
		m.sof_seen = true;
		m.now_ms += p->silent_ms;
		model_tick(&m, p);       /* SOF keeps it connected */
		CHECK(m.state == M_CONNECTED,
		    "model: SOF activity did not prevent silent detach");
		m.now_ms += 1;
		model_tick(&m, p);       /* restart silent window */
		m.now_ms += p->silent_ms - 1;
		model_tick(&m, p);
		CHECK(m.state == M_CONNECTED, "model: silent detach fired early");
		m.now_ms += 1;
		model_tick(&m, p);
		CHECK(m.state == M_DISCONNECTED && m.pulses == pulses,
		    "model: silent detach did not arm recovery");
		CHECK(!m.configured,
		    "model: silent detach left configured set (would oscillate)");
		model_tick(&m, p);
		CHECK(m.state == M_DISCONNECTED,
		    "model: configured override revived silent-detached link");
		CHECK(m.pulses == pulses + 1u,
		    "model: silent detach did not probe immediately");
		/* A later tick must not revive it either; backoff continues. */
		m.now_ms = m.next_at_ms;
		model_tick(&m, p);
		CHECK(m.state == M_DISCONNECTED && m.pulses == pulses + 2u,
		    "model: recovery after silent detach stopped pulsing");
	}

	/* 4. Disconnect arms immediate probe; another unplug/replug cycle works. */
	{
		unsigned p_before = m.pulses;
		model_disconnected(&m, p);
		model_tick(&m, p);
		CHECK(m.pulses == p_before + 1u,
		    "model: disconnect did not probe immediately");
	}

	/* 5. Quiesce mid-pulse: restore is skipped and state sticks. */
	model_disconnected(&m, p);
	m.quiesce_mid_pulse = true; /* quiesce lands while thread is in delay() */
	model_tick(&m, p);
	CHECK(m.soft_conn == false, "model: pullup restored after quiesce");
	model_tick(&m, p);
	CHECK(m.state == M_QUIESCED, "model: state not QUIESCED");
	{
		unsigned pulses = m.pulses;
		m.now_ms += 100000;
		model_tick(&m, p);
		CHECK(m.pulses == pulses, "model: pulsed after quiesce");
	}
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : DRIVER_DEFAULT;
	char *src = read_file(path, NULL);
	struct params p;

	if (src == NULL) {
		return 2;
	}
	p.pulldown_us = (uint32_t)parse_define_u(src, "USB_HOTPLUG_PULLDOWN_US");
	p.bmin_ms = (uint32_t)parse_define_u(src, "USB_HOTPLUG_BACKOFF_MIN_MS");
	p.bmax_ms = (uint32_t)parse_define_u(src, "USB_HOTPLUG_BACKOFF_MAX_MS");
	p.grace_ms = (uint32_t)parse_define_u(src, "USB_HOTPLUG_PROBE_GRACE_MS");
	p.silent_ms = (uint32_t)parse_define_u(src, "USB_HOTPLUG_SILENT_MS");

	test_source_static(src);
	if (p.pulldown_us != 0 && p.bmin_ms != 0 && p.bmax_ms != 0 &&
	    p.grace_ms != 0 && p.silent_ms != 0) {
		test_model(&p);
	} else {
		CHECK(false, "failed to parse hotplug tunables from %s", path);
	}
	free(src);

	if (failures != 0) {
		fprintf(stderr, "usb_hotplug_recovery_test: %d/%d checks failed\n",
		    failures, checks);
		return 1;
	}
	printf("usb_hotplug_recovery_test: PASS (%d checks)\n", checks);
	return 0;
}