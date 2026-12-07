/*
 * HakiOS MT6895 Bluetooth Skywalk kernel pipe (adapted from UniXNU nx_kpipe_uart.c
 * and XNU nx_kpipe_loopback.c) for iOS 16.5 bluetoothd H4 transport.
 *
 * bluetoothd opens kern_control "com.apple.uart.sk.bluetooth", sets slot params
 * via setsockopt, reads the 16-byte nexus instance UUID via getsockopt (0x40105412),
 * and opens a Skywalk channel on it. TX slots carry H4 packets from bluetoothd to
 * hakios_bt_uart_tx() (MT6895 AP BTIF); controller H4 packets arrive via
 * hakios_bt_sk_rx() and are placed onto the Skywalk RX ring.
 */
#include <skywalk/os_skywalk_private.h>
#include <skywalk/nexus/kpipe/nx_kernel_pipe.h>
/*
 * thread_terminate_self(), for the bring-up thread to end itself when a step fails.
 *
 * Declared here rather than pulled in with <kern/thread.h>: the Skywalk private header
 * this file starts from already fixes the set of kernel headers it wants, and adding
 * thread.h on top of it did not make the declaration visible (the call was still
 * reported as undeclared). An extern of the one function used is the smaller change and
 * the one hakios.mt6895_connsys.c already makes for the same reason.
 */
extern void thread_terminate_self(void);

extern void hakios_bt_uart_tx(const uint8_t *p, unsigned n);

#define KBU_FIFO 64
#define KBU_PKT  1100

static LCK_MTX_DECLARE_ATTR(kbu_lock, &sk_lock_group, &sk_lock_attr);
static nexus_controller_t kbu_ncd;
static uuid_t kbu_dom_uuid, kbu_prov_uuid, kbu_nx_uuid;
static int kbu_ready, kbu_connected;
static uint64_t kbu_bufsz = 1024;
static kern_channel_ring_t kbu_rxring, kbu_txring;
static kern_pbufpool_t kbu_tx_pp, kbu_rx_pp;
static uint8_t kbu_fifo[KBU_FIFO][KBU_PKT];
static uint16_t kbu_len[KBU_FIFO];
static unsigned kbu_head, kbu_count, kbu_dropped, kbu_rx_total, kbu_tx_total;

static errno_t
kbu_dom_init(kern_nexus_domain_provider_t domprov)
{
#pragma unused(domprov)
	return 0;
}

static void
kbu_dom_fini(kern_nexus_domain_provider_t domprov)
{
#pragma unused(domprov)
}

static errno_t
kbu_pre_connect(kern_nexus_provider_t nxprov, proc_t p, kern_nexus_t nexus,
    nexus_port_t nexus_port, kern_channel_t channel, void **ch_ctx)
{
#pragma unused(nxprov, p, nexus_port)
	errno_t error = kern_nexus_get_pbufpool(nexus, &kbu_tx_pp, &kbu_rx_pp);
	*ch_ctx = (void *)channel;
	printf("connsys: bt-sk pre_connect pbufpool err=%d tx_pp=%p rx_pp=%p\n",
	    error, (void *)kbu_tx_pp, (void *)kbu_rx_pp);
	return error;
}

static errno_t
kbu_connected_cb(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_t channel)
{
#pragma unused(nxprov, nexus, channel)
	lck_mtx_lock(&kbu_lock);
	kbu_connected = 1;
	lck_mtx_unlock(&kbu_lock);
	printf("connsys: bt-sk channel connected\n");
	return 0;
}

static void
kbu_pre_disconnect(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_t channel)
{
#pragma unused(nxprov, nexus, channel)
}

static void
kbu_disconnected(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_t channel)
{
#pragma unused(nxprov, nexus, channel)
	lck_mtx_lock(&kbu_lock);
	kbu_connected = 0;
	kbu_count = 0;
	lck_mtx_unlock(&kbu_lock);
	printf("connsys: bt-sk channel disconnected (tx=%u rx=%u drop=%u)\n",
	    kbu_tx_total, kbu_rx_total, kbu_dropped);
}

static errno_t
kbu_ring_init(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_t channel, kern_channel_ring_t ring, boolean_t is_tx_ring,
    void **ring_ctx)
{
#pragma unused(nxprov, nexus, channel)
	if (is_tx_ring) {
		kbu_txring = ring;
	} else {
		kbu_rxring = ring;
	}
	*ring_ctx = (void *)ring;
	printf("connsys: bt-sk %s ring init\n", is_tx_ring ? "tx" : "rx");
	return 0;
}

static void
kbu_ring_fini(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_ring_t ring)
{
#pragma unused(nxprov, nexus)
	if (ring == kbu_txring) {
		kbu_txring = NULL;
	} else if (ring == kbu_rxring) {
		kbu_rxring = NULL;
	}
}

static errno_t
kbu_slot_init(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_ring_t ring, channel_slot_t slot, uint32_t slot_id,
    struct kern_slot_prop **slot_prop_addr, void **pslot_ctx)
{
#pragma unused(nxprov, nexus, ring, slot_id)
	*pslot_ctx = (void *)slot;
	*slot_prop_addr = NULL;
	return 0;
}

static void
kbu_slot_fini(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_ring_t ring, channel_slot_t slot, uint32_t slot_id)
{
#pragma unused(nxprov, nexus, ring, slot, slot_id)
}

/* bluetoothd -> MT6895 BTIF: each TX slot carries one H4 packet */
static errno_t
kbu_sync_tx(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_ring_t ring, uint32_t flags)
{
#pragma unused(nxprov, nexus, flags)
	struct kern_channel_ring_stat_increment stats;
	kern_channel_slot_t ts, pts = NULL;
	kern_packet_t ph;
	kern_buflet_t buf;

	ts = kern_channel_get_next_slot(ring, NULL, NULL);
	if (ts == NULL) {
		return 0;
	}
	bzero(&stats, sizeof(stats));
	do {
		ph = kern_channel_slot_get_packet(ring, ts);
		if (ph != 0) {
			buf = kern_packet_get_next_buflet(ph, NULL);
			if (buf != NULL) {
				uint8_t *baddr = kern_buflet_get_data_address(buf);
				uint16_t dlen = kern_buflet_get_data_length(buf);
				uint16_t doff = kern_buflet_get_data_offset(buf);
				if (baddr != NULL && dlen != 0) {
					hakios_bt_uart_tx(baddr + doff, dlen);
					stats.kcrsi_slots_transferred++;
					stats.kcrsi_bytes_transferred += dlen;
					kbu_tx_total++;
				}
			}
			(void)kern_channel_slot_detach_packet(ring, ts, ph);
			kern_pbufpool_free(kbu_tx_pp ? kbu_tx_pp : kbu_rx_pp, ph);
		}
		pts = ts;
		ts = kern_channel_get_next_slot(ring, ts, NULL);
	} while (ts != NULL);
	kern_channel_advance_slot(ring, pts);
	kern_channel_increment_ring_stats(ring, &stats);
	(void)kern_channel_reclaim(ring);
	return 0;
}

/* MT6895 BTIF -> bluetoothd: copy queued H4 packets into free RX slots */
static errno_t
kbu_sync_rx(kern_nexus_provider_t nxprov, kern_nexus_t nexus,
    kern_channel_ring_t ring, uint32_t flags)
{
#pragma unused(nxprov, nexus, flags)
	struct kern_channel_ring_stat_increment stats;
	kern_channel_slot_t rs, prs = NULL;

	(void)kern_channel_reclaim(ring);
	bzero(&stats, sizeof(stats));
	lck_mtx_lock(&kbu_lock);
	rs = kern_channel_get_next_slot(ring, NULL, NULL);
	while (rs != NULL && kbu_count != 0 && kbu_rx_pp != NULL) {
		kern_packet_t ph = 0;
		const unsigned n = kbu_len[kbu_head];
		if (kern_pbufpool_alloc_nosleep(kbu_rx_pp, 1, &ph) != 0 || ph == 0) {
			break;
		}
		kern_buflet_t buf = kern_packet_get_next_buflet(ph, NULL);
		uint8_t *baddr = buf ? kern_buflet_get_data_address(buf) : NULL;
		if (baddr == NULL || n > kbu_bufsz) {
			kern_pbufpool_free(kbu_rx_pp, ph);
			kbu_head = (kbu_head + 1) % KBU_FIFO;
			kbu_count--;
			kbu_dropped++;
			continue;
		}
		memcpy(baddr, kbu_fifo[kbu_head], n);
		(void)kern_buflet_set_data_offset(buf, 0);
		(void)kern_buflet_set_data_length(buf, (uint16_t)n);
		(void)kern_packet_finalize(ph);
		(void)kern_channel_slot_attach_packet(ring, rs, ph);
		stats.kcrsi_slots_transferred++;
		stats.kcrsi_bytes_transferred += n;
		kbu_head = (kbu_head + 1) % KBU_FIFO;
		kbu_count--;
		prs = rs;
		rs = kern_channel_get_next_slot(ring, rs, NULL);
	}
	lck_mtx_unlock(&kbu_lock);
	if (prs != NULL) {
		kern_channel_advance_slot(ring, prs);
		kern_channel_increment_ring_stats(ring, &stats);
	}
	return 0;
}

void
hakios_bt_sk_rx(const uint8_t *p, unsigned n)
{
	kern_channel_ring_t rx;

	lck_mtx_lock(&kbu_lock);
	if (!kbu_connected || n > KBU_PKT) {
		lck_mtx_unlock(&kbu_lock);
		return;
	}
	if (kbu_count >= KBU_FIFO) {
		kbu_dropped++;
		lck_mtx_unlock(&kbu_lock);
		return;
	}
	{
		const unsigned at = (kbu_head + kbu_count) % KBU_FIFO;
		memcpy(kbu_fifo[at], p, n);
		kbu_len[at] = (uint16_t)n;
		kbu_count++;
		kbu_rx_total++;
		rx = kbu_rxring;
	}
	lck_mtx_unlock(&kbu_lock);
	if (rx != NULL) {
		(void)kern_channel_notify(rx, 0);
	}
}

int
hakios_bt_sk_connected(void)
{
	return kbu_connected;
}

int
hakios_bt_sk_uuid(uint8_t *out16)
{
	if (!kbu_ready) {
		return ENXIO;
	}
	memcpy(out16, kbu_nx_uuid, 16);
	return 0;
}

static void
kbu_start(void *param, wait_result_t wres)
{
#pragma unused(param, wres)
	nexus_attr_t nxa = NULL;
	errno_t error;

	struct kern_nexus_domain_provider_init dom_init = {
		.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxdpi_flags = 0,
		.nxdpi_init = kbu_dom_init,
		.nxdpi_fini = kbu_dom_fini,
	};
	struct kern_nexus_provider_init prov_init = {
		.nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxpi_flags = NXPIF_VIRTUAL_DEVICE,
		.nxpi_pre_connect = kbu_pre_connect,
		.nxpi_connected = kbu_connected_cb,
		.nxpi_pre_disconnect = kbu_pre_disconnect,
		.nxpi_disconnected = kbu_disconnected,
		.nxpi_ring_init = kbu_ring_init,
		.nxpi_ring_fini = kbu_ring_fini,
		.nxpi_slot_init = kbu_slot_init,
		.nxpi_slot_fini = kbu_slot_fini,
		.nxpi_sync_tx = kbu_sync_tx,
		.nxpi_sync_rx = kbu_sync_rx,
		.nxpi_tx_doorbell = NULL,
	};
	struct kern_nexus_init nx_init = {
		.nxi_version = KERN_NEXUS_CURRENT_VERSION,
		.nxi_flags = 0,
		.nxi_tx_pbufpool = NULL,
		.nxi_rx_pbufpool = NULL,
	};

	error = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE,
	    (const uint8_t *)"hakios_bt_uart", &dom_init, sizeof(dom_init), &kbu_dom_uuid);
	if (error != 0) {
		printf("connsys: bt-sk domain provider failed (%d)\n", error);
		thread_terminate_self();
		return;
	}
	error = kern_nexus_controller_create(&kbu_ncd);
	if (error != 0) {
		printf("connsys: bt-sk controller failed (%d)\n", error);
		thread_terminate_self();
		return;
	}
	error = kern_nexus_attr_create(&nxa);
	if (error != 0) {
		printf("connsys: bt-sk attr failed (%d)\n", error);
		thread_terminate_self();
		return;
	}
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_ANONYMOUS, 1);
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, kbu_bufsz);
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_SLOTS, 63);
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_SLOTS, 63);
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_TX_RINGS, 1);
	(void)kern_nexus_attr_set(nxa, NEXUS_ATTR_RX_RINGS, 1);
	error = kern_nexus_controller_register_provider(kbu_ncd, kbu_dom_uuid,
	    (const uint8_t *)"com.apple.nexus.hakios_bt_uart",
	    &prov_init, sizeof(prov_init), nxa, &kbu_prov_uuid);
	if (error != 0) {
		printf("connsys: bt-sk register provider failed (%d)\n", error);
		kern_nexus_attr_destroy(nxa);
		thread_terminate_self();
		return;
	}
	(void)kern_nexus_controller_read_provider_attr(kbu_ncd, kbu_prov_uuid, nxa);
	{
		uint64_t v = 0;
		(void)kern_nexus_attr_get(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, &v);
		kbu_bufsz = v ? v : kbu_bufsz;
		printf("connsys: bt-sk provider buf=%llu\n", (unsigned long long)v);
	}
	kern_nexus_attr_destroy(nxa);
	error = kern_nexus_controller_alloc_provider_instance(kbu_ncd, kbu_prov_uuid,
	    (void *)&kbu_ready, NULL, &kbu_nx_uuid, &nx_init);
	if (error != 0) {
		printf("connsys: bt-sk alloc instance failed (%d)\n", error);
		thread_terminate_self();
		return;
	}
	kbu_ready = 1;
	{
		uuid_string_t s;
		uuid_unparse_upper(kbu_nx_uuid, s);
		printf("connsys: bt-sk nexus instance %s READY!\n", s);
	}
	thread_terminate_self();
}

void
hakios_bt_sk_start(void)
{
	thread_t th;

	if (kernel_thread_start(kbu_start, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
}
