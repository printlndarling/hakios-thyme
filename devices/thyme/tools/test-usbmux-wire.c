/* Link with hakios.thyme_usbmux.c to test the same parser used by XNU. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hakios.thyme_usbmux.h"

static const uint8_t version[] = {
	0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0,
};
static const uint8_t reply_version[] = {
	0, 0, 0, 0, 0, 0, 0, 20, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
};
static const uint8_t syn[] = {
	0, 0, 0, 6, 0, 0, 0, 28, 0xc0, 0, 0xf2, 0x7e,
	0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0x50, 2, 0x02, 0, 0, 0, 0, 0,
};
static const uint8_t reset[] = {
	0, 0, 0, 6, 0, 0, 0, 28, 0xf2, 0x7e, 0xc0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0x50, 0x14, 0, 0, 0, 0, 0, 0,
};

static void
open_lockdown(uint8_t *reply)
{
	assert(thyme_usbmux_feed(version, sizeof(version), reply) == 20);
	assert(thyme_usbmux_feed(syn, sizeof(syn), reply) == 28);
	assert(reply[21] == 0x12 && reply[15] == 0 && reply[19] == 0);
}

static void
put32(uint8_t *p, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) {
		p[i] = value >> (24 - 8 * i);
	}
}

static int
tcp_from(uint16_t source, uint16_t port, uint8_t flags, const uint8_t *payload, unsigned length, uint32_t sequence,
    uint32_t acknowledgement, uint8_t *reply)
{
	uint8_t packet[512];
	assert(length <= sizeof(packet) - sizeof(syn));
	memcpy(packet, syn, sizeof(syn));
	put32(packet + 4, sizeof(syn) + length);
	put32(packet + 12, sequence);
	put32(packet + 16, acknowledgement);
	packet[8] = (uint8_t)(source >> 8);
	packet[9] = (uint8_t)source;
	packet[10] = (uint8_t)(port >> 8);
	packet[11] = (uint8_t)port;
	packet[21] = flags;
	if (length) {
		memcpy(packet + sizeof(syn), payload, length);
	}
	return thyme_usbmux_feed(packet, sizeof(syn) + length, reply);
}

static int
tcp(uint16_t port, uint8_t flags, const uint8_t *payload, unsigned length, uint32_t sequence,
    uint32_t acknowledgement, uint8_t *reply)
{
	return tcp_from(0xc000, port, flags, payload, length, sequence, acknowledgement, reply);
}

static int
read_request(struct thyme_lockdown_message *message, unsigned capacity)
{
	int length;
	do {
		length = thyme_usbmux_request(message, capacity);
	} while (length == THYME_LOCKDOWN_HEADER_SIZE && message->transaction == THYME_LOCKDOWN_CLOSED);
	return length > 0 ? length - (int)THYME_LOCKDOWN_HEADER_SIZE : length;
}

static int
data(const uint8_t *payload, unsigned length, uint32_t sequence, uint32_t acknowledgement, uint8_t *reply)
{
	return tcp(THYME_LOCKDOWN_PORT, length ? 0x18 : 0x10, payload, length, sequence, acknowledgement, reply);
}

static void
lockdown_mailbox(uint8_t *reply)
{
	const uint8_t body[] = {0, 0, 0, 1, 'x'};
	struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	assert(data(body, 2, 1, 1, reply) < 0); /* out of sequence */
	assert(data(body, 2, 0, 1, reply) == 28);
	assert(reply[21] == 0x10 && reply[19] == 2);
	assert(!thyme_usbmux_pending());
	assert(read_request(&message, sizeof(message.data)) == 0);
	assert(data(body + 2, 3, 2, 1, reply) == 0);
	assert(thyme_usbmux_pending());
	assert(read_request(&message, sizeof(message.data)) == sizeof(body));
	assert(memcmp(message.data, body, sizeof(body)) == 0);
	assert(read_request(&message, sizeof(message.data)) == 0);
	assert(!thyme_usbmux_submit(&message, sizeof(body) - 1));
	assert(thyme_usbmux_complete(reply, false) == 0);

	thyme_usbmux_reset();
	open_lockdown(reply);
	assert(data(body, sizeof(body), 0, 1, reply) == 0);
	assert(!thyme_usbmux_submit(&message, sizeof(body)));
	uint32_t old = message.transaction;
	assert(read_request(&message, sizeof(message.data)) == sizeof(body));
	assert(old != message.transaction);
	message.data[4] = 'y';
	assert(thyme_usbmux_submit(&message, sizeof(body)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(body));
	assert(reply[21] == 0x18 && reply[15] == 1 && reply[19] == 5);
	assert(reply[32] == 'y');

	assert(data(body, sizeof(body), 5, 6, reply) == 0);
	assert(thyme_usbmux_complete(reply, true) == 28 && reply[21] == 0x14);
	assert(!thyme_usbmux_pending());
	assert(!thyme_usbmux_submit(&message, sizeof(body)));
	open_lockdown(reply);
	assert(data(body, sizeof(body), 0, 1, reply) == 0);
	thyme_usbmux_service(false);
	assert(thyme_usbmux_complete(reply, false) == 28 && reply[21] == 0x14);
	assert(thyme_usbmux_feed(syn, sizeof(syn), reply) == 28 && reply[21] == 0x14);
}

static void
large_record(uint8_t *reply)
{
	static uint8_t body[THYME_LOCKDOWN_MESSAGE_MAX];
	static struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	put32(body, sizeof(body) - 4);
	for (unsigned at = 4; at < sizeof(body); at++) {
		body[at] = (uint8_t)(at ^ (at >> 8));
	}
	for (unsigned offset = 0; offset < sizeof(body);) {
		unsigned remaining = sizeof(body) - offset;
		unsigned size = remaining > 484 ? 484 : remaining;
		int length = data(body + offset, size, offset, 1, reply);
		assert(length == (size == remaining ? 0 : 28));
		offset += size;
	}
	assert(read_request(&message, 1024) == -1);
	assert(read_request(&message, sizeof(message.data)) == sizeof(body));
	assert(memcmp(message.data, body, sizeof(body)) == 0);
	assert(thyme_usbmux_submit(&message, sizeof(body)));
	int length = thyme_usbmux_complete(reply, false);
	for (unsigned offset = 0;;) {
		assert(length > 28 && length <= 508);
		unsigned size = (unsigned)length - 28;
		assert(size <= sizeof(body) - offset);
		assert(memcmp(reply + 28, body + offset, size) == 0);
		offset += size;
		if (offset == sizeof(body)) {
			assert(reply[21] == 0x18);
			break;
		}
		assert(reply[21] == 0x10);
		assert(data(NULL, 0, sizeof(body), offset, reply) < 0); /* reject a stale ack */
		length = data(NULL, 0, sizeof(body), offset + 1, reply);
	}
	uint8_t oversized[4];
	put32(oversized, sizeof(body) - 3);
	assert(data(oversized, sizeof(oversized), sizeof(body), sizeof(body) + 1, reply) == 28);
	assert(reply[21] == 0x14);
	open_lockdown(reply);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
tls_upgrade(uint8_t *reply)
{
	const uint8_t plist[] = {0, 0, 0, 1, 'x'};
	const uint8_t record[] = {22, 3, 1, 0, 1, 42};
	const uint8_t oversize[] = {22, 3, 1, 0x48, 1};
	struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	uint32_t start = message.transaction;
	assert((start & THYME_LOCKDOWN_TLS_RECORD) == 0);
	message.transaction |= THYME_LOCKDOWN_START_TLS;
	assert(!thyme_usbmux_submit(&message, 0));
	assert(thyme_usbmux_submit(&message, sizeof(plist)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist));

	assert(data(record, 3, sizeof(plist), sizeof(plist) + 1, reply) == 28);
	assert(!thyme_usbmux_pending());
	assert(data(record + 3, 3, sizeof(plist) + 3, sizeof(plist) + 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	assert((message.transaction & THYME_LOCKDOWN_TLS_RECORD) != 0);
	assert(memcmp(message.data, record, sizeof(record)) == 0);
	uint32_t transaction = message.transaction;
	message.transaction = start;
	assert(!thyme_usbmux_submit(&message, sizeof(record)));
	message.transaction = transaction | THYME_LOCKDOWN_START_TLS;
	assert(!thyme_usbmux_submit(&message, 0));
	message.transaction = transaction;
	assert(thyme_usbmux_submit(&message, 0));
	assert(!thyme_usbmux_submit(&message, 0));
	assert(thyme_usbmux_complete(reply, false) == 28);
	assert(reply[21] == 0x10);
	unsigned seq = sizeof(plist) + sizeof(record);
	assert(data(record, sizeof(record), seq, sizeof(plist) + 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	assert(thyme_usbmux_submit(&message, sizeof(record)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(record));
	assert(reply[21] == 0x18 && memcmp(reply + 28, record, sizeof(record)) == 0);
	assert(data(oversize, sizeof(oversize), seq + sizeof(record), seq + 1, reply) == 28);
	assert(reply[21] == 0x14);
	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	assert((message.transaction & THYME_LOCKDOWN_TLS_RECORD) == 0);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
service_admission(uint8_t *reply, uint16_t port, uint32_t service_flag, uint32_t offer_flag)
{
	const uint8_t plist[] = {0, 0, 0, 1, 'x'};
	const uint8_t record[] = {22, 3, 1, 0, 1, 42};
	struct thyme_lockdown_message message;
	const uint16_t other = port == THYME_DIAGNOSTICS_PORT ? THYME_AFC_PORT : THYME_DIAGNOSTICS_PORT;

	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	assert(thyme_usbmux_feed(version, sizeof(version), reply) == 20);
	assert(tcp(port, 2, NULL, 0, UINT32_MAX, 0, reply) == 28 && reply[21] == 0x14);

	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	message.transaction |= offer_flag;
	assert(!thyme_usbmux_submit(&message, sizeof(plist)));
	message.transaction ^= offer_flag | THYME_LOCKDOWN_START_TLS;
	assert(thyme_usbmux_submit(&message, sizeof(plist)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist));

	assert(data(record, sizeof(record), sizeof(plist), sizeof(plist) + 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	message.transaction |= offer_flag;
	assert(!thyme_usbmux_submit(&message, 0));
	assert(thyme_usbmux_submit(&message, sizeof(record)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(record));

	assert(tcp(THYME_LOCKDOWN_PORT, 4, NULL, 0, sizeof(plist) + sizeof(record), 0, reply) == 0);
	assert(tcp(other, 2, NULL, 0, UINT32_MAX, 0, reply) == 28 && reply[21] == 0x14);
	assert(tcp(port, 2, NULL, 0, UINT32_MAX, 0, reply) == 28 && reply[21] == 0x12);
	assert(tcp(port, 0x10, NULL, 0, 0, 1, reply) == 0);
	assert(!thyme_usbmux_pending());
	assert(tcp(port, 0x18, record, sizeof(record), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	const uint32_t flags = service_flag | THYME_LOCKDOWN_TLS_RECORD;
	assert((message.transaction & (flags | THYME_LOCKDOWN_NEW_SERVICE)) == (flags | THYME_LOCKDOWN_NEW_SERVICE));
	assert(thyme_usbmux_submit(&message, 0));
	assert(thyme_usbmux_complete(reply, false) == 28 && reply[21] == 0x10);

	if (port == THYME_SYSLOG_PORT) {
		assert(tcp(port, 0x10, NULL, 0, sizeof(record), 1, reply) == 0);
		assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
		assert((message.transaction & (flags | THYME_LOCKDOWN_CONTINUE)) == (flags | THYME_LOCKDOWN_CONTINUE));
		assert(thyme_usbmux_submit(&message, 0));
		assert(thyme_usbmux_complete(reply, false) == 28 && reply[21] == 0x10);
		assert(!thyme_usbmux_pending());
	}
	assert(tcp(port, 0x18, record, sizeof(record), sizeof(record), 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	assert((message.transaction & (flags | THYME_LOCKDOWN_NEW_SERVICE)) == flags);
	message.transaction |= offer_flag;
	assert(!thyme_usbmux_submit(&message, sizeof(record)));
	message.transaction ^= offer_flag | THYME_LOCKDOWN_ABORT;
	assert(thyme_usbmux_submit(&message, 0));
	assert(thyme_usbmux_complete(reply, false) == 28 && reply[21] == 0x14);
	assert(reply[8] == (uint8_t)(port >> 8) && reply[9] == (uint8_t)port);
	assert(tcp(port, 2, NULL, 0, UINT32_MAX, 0, reply) == 28 && reply[21] == 0x14);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
concurrent_connections(uint8_t *reply)
{
	const uint8_t body[] = {0, 0, 0, 1, 'x'};
	const uint16_t source = 0xc001, port = THYME_LOCKDOWN_PORT;
	struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	while (thyme_usbmux_has_events()) {
		assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
	}
	assert(tcp_from(source, port, 2, NULL, 0, 8, 0, reply) == 28 && reply[21] == 0x12);
	assert(data(body, 2, 0, 1, reply) == 28);
	assert(tcp_from(source, port, 0x18, body, sizeof(body), 9, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(body));
	uint32_t second = message.connection;
	message.connection ^= 0x100;
	assert(!thyme_usbmux_submit(&message, sizeof(body)));
	message.connection = second;
	assert(thyme_usbmux_submit(&message, sizeof(body)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(body) && reply[11] == 1);
	assert(data(body + 2, 3, 2, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(body));
	uint32_t first = message.connection;
	assert(first != second && memcmp(body, message.data, sizeof(body)) == 0);
	assert(thyme_usbmux_submit(&message, sizeof(body)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(body) && reply[11] == 0);
	assert(tcp_from(source, port, 4, NULL, 0, 14, 6, reply) == 0);
	assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
	assert(message.transaction == THYME_LOCKDOWN_CLOSED && message.connection == second);
	assert(data(body, sizeof(body), 5, 6, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(body) && message.connection == first);
	assert(thyme_usbmux_submit(&message, sizeof(body)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(body));
	thyme_usbmux_reset();
	assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE && message.connection == first);
	assert(thyme_usbmux_request(&message, 0) == 0);
	thyme_usbmux_service(false);
}

static void
streamed_tls_response(uint8_t *reply)
{
	const uint8_t plist[] = {0, 0, 0, 1, 'x'};
	const uint8_t record[] = {22, 3, 1, 0, 1, 42};
	const uint32_t seq = sizeof(plist) + sizeof(record);
	const unsigned total = 4u * 1024u * 1024u + 123u;
	static struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	message.transaction |= THYME_LOCKDOWN_MORE;
	assert(!thyme_usbmux_submit(&message, sizeof(plist)));
	message.transaction ^= THYME_LOCKDOWN_MORE | THYME_LOCKDOWN_START_TLS;
	assert(thyme_usbmux_submit(&message, sizeof(plist)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist));
	uint32_t ack = sizeof(plist) + 1;
	assert(data(record, sizeof(record), sizeof(plist), ack, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	uint32_t id = message.connection;

	for (unsigned offset = 0; offset < total;) {
		unsigned size = total - offset;
		if (size > sizeof(message.data)) size = sizeof(message.data);
		bool more = size < total - offset;
		uint32_t request = message.transaction;
		for (unsigned i = 0; i < size; i++) {
			unsigned absolute = offset + i;
			message.data[i] = (uint8_t)(absolute ^ (absolute >> 12));
		}
		if (more) {
			message.transaction |= THYME_LOCKDOWN_MORE;
			assert(!thyme_usbmux_submit(&message, 0));
		}
		assert(thyme_usbmux_submit(&message, size));
		int n = thyme_usbmux_complete(reply, false);
		for (unsigned read = 0; read < size;) {
			assert(n > 28 && n <= 508);
			unsigned bytes = (unsigned)n - 28;
			assert(bytes <= size - read);
			assert(memcmp(reply + 28, message.data + read, bytes) == 0);
			read += bytes;
			ack += bytes;
			assert(reply[21] == (read == size && !more ? 0x18 : 0x10));
			if (read < size) n = data(NULL, 0, seq, ack, reply);
		}
		offset += size;
		if (offset == sizeof(message.data)) {
			/* A different stream can respond before this transfer acknowledges its last segment. */
			assert(tcp_from(0xc001, THYME_LOCKDOWN_PORT, 2, NULL, 0, 20, 0, reply) == 28 && reply[21] == 0x12);
			assert(tcp_from(0xc001, THYME_LOCKDOWN_PORT, 0x18, plist, sizeof(plist), 21, 1, reply) == 0);
			struct thyme_lockdown_message other;
			assert(read_request(&other, sizeof(other.data)) == sizeof(plist));
			assert(other.connection != id && thyme_usbmux_submit(&other, sizeof(plist)));
			assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist) && reply[11] == 1);
		}
		if (!more) break;
		assert(!thyme_usbmux_pending());
		assert(data(NULL, 0, seq, ack - 1, reply) < 0);
		assert(data(NULL, 0, seq, ack, reply) == 0 && thyme_usbmux_pending());
		assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
		uint32_t next = message.transaction;
		assert(message.connection == id && next != request);
		assert(next & THYME_LOCKDOWN_CONTINUE);
		assert(next & THYME_LOCKDOWN_TLS_RECORD);
		assert(!thyme_usbmux_submit(&message, 0));
		message.transaction = request;
		assert(!thyme_usbmux_submit(&message, sizeof(record)));
		message.transaction = next;
	}
	assert(!thyme_usbmux_pending());
	assert(data(record, sizeof(record), seq, ack, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	message.transaction |= THYME_LOCKDOWN_MORE;
	assert(thyme_usbmux_submit(&message, sizeof(record)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(record) && reply[21] == 0x10);
	assert(data(NULL, 0, seq + sizeof(record), ack + sizeof(record), reply) == 0);
	assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
	uint32_t stale = message.transaction;
	assert(thyme_usbmux_complete(reply, true) == 28 && reply[21] == 0x14);
	assert(!thyme_usbmux_submit(&message, sizeof(record)) && message.transaction == stale);
	assert(thyme_usbmux_request(&message, 0) == THYME_LOCKDOWN_HEADER_SIZE);
	assert(message.transaction == THYME_LOCKDOWN_CLOSED && message.connection == id);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
parallel_service_offers(uint8_t *reply)
{
	const uint8_t plist[] = {0, 0, 0, 1, 'x'};
	const uint8_t record[] = {22, 3, 1, 0, 1, 42};
	struct thyme_lockdown_message message;
	thyme_usbmux_reset();
	thyme_usbmux_service(true);
	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	message.transaction |= THYME_LOCKDOWN_START_TLS;
	assert(thyme_usbmux_submit(&message, sizeof(plist)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist));
	assert(data(record, sizeof(record), sizeof(plist), sizeof(plist) + 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(record));
	message.transaction |= THYME_LOCKDOWN_OFFER_DIAGNOSTICS | THYME_LOCKDOWN_OFFER_AFC;
	assert(thyme_usbmux_submit(&message, sizeof(record)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(record));
	assert(tcp_from(0xc001, THYME_AFC_PORT, 2, NULL, 0, 10, 0, reply) == 28 && reply[21] == 0x12);
	assert(tcp_from(0xc002, THYME_DIAGNOSTICS_PORT, 2, NULL, 0, 20, 0, reply) == 28 && reply[21] == 0x12);
	assert(tcp_from(0xc003, THYME_AFC_PORT, 2, NULL, 0, 30, 0, reply) == 28 && reply[21] == 0x14);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
streamed_tls_upload_chunk(uint8_t *reply, unsigned tcp_chunk)
{
	const uint8_t plist[] = {0, 0, 0, 1, 'x'};
	static struct thyme_lockdown_message message;
	static uint8_t upload[5u * 16413u];
	static uint8_t packet[65536u];
	for (unsigned r = 0; r < 5u; r++) {
		uint8_t *rec = upload + r * 16413u;
		rec[0] = 23;
		rec[1] = 3;
		rec[2] = 3;
		rec[3] = (uint8_t)(16408u >> 8);
		rec[4] = (uint8_t)(16408u & 0xffu);
		for (unsigned i = 5u; i < 16413u; i++) {
			rec[i] = (uint8_t)(r * 37u + i);
		}
	}
	thyme_usbmux_reset();
	thyme_usbmux_apple_mode(true);
	thyme_usbmux_service(true);
	open_lockdown(reply);
	assert(data(plist, sizeof(plist), 0, 1, reply) == 0);
	assert(read_request(&message, sizeof(message.data)) == sizeof(plist));
	message.transaction |= THYME_LOCKDOWN_START_TLS;
	assert(thyme_usbmux_submit(&message, sizeof(plist)));
	assert(thyme_usbmux_complete(reply, false) == 28 + sizeof(plist));

	uint32_t seq = sizeof(plist), ack = sizeof(plist) + 1;
	unsigned sent = 0, received = 0;
	while (sent < sizeof(upload)) {
		unsigned chunk = sizeof(upload) - sent;
		if (chunk > tcp_chunk) chunk = tcp_chunk;
		memcpy(packet, syn, sizeof(syn));
		put32(packet + 4, sizeof(syn) + chunk);
		put32(packet + 12, seq);
		put32(packet + 16, ack);
		packet[21] = 0x18;
		memcpy(packet + sizeof(syn), upload + sent, chunk);
		sent += chunk;
		seq += chunk;

		unsigned frame_len = sizeof(syn) + chunk;
		int n = 0;
		for (unsigned off = 0; off < frame_len;) {
			unsigned usb = frame_len - off;
			if (usb > 512u) usb = 512u;
			n = thyme_usbmux_feed(packet + off, usb, reply);
			off += usb;
			if (off < frame_len) assert(n == 0);
		}
		if (n == 28) {
			assert(reply[21] == 0x10 && !thyme_usbmux_pending());
			continue;
		}
		assert(n == 0);
		while (thyme_usbmux_pending()) {
			int got = read_request(&message, sizeof(message.data));
			assert(got > 0 && received + (unsigned)got <= sizeof(upload));
			assert(memcmp(message.data, upload + received, (unsigned)got) == 0);
			received += (unsigned)got;
			assert(thyme_usbmux_submit(&message, 0));
			assert(thyme_usbmux_complete(reply, false) == 28 && reply[21] == 0x10);
		}
	}
	assert(received == sizeof(upload));
	thyme_usbmux_apple_mode(false);
	thyme_usbmux_reset();
	thyme_usbmux_service(false);
}

static void
streamed_tls_upload(uint8_t *reply)
{
	streamed_tls_upload_chunk(reply, 16356u);
	streamed_tls_upload_chunk(reply, 49124u);
}

int
main(void)
{
	uint8_t reply[512], combined[sizeof(version) + sizeof(syn)];
	for (unsigned split = 1; split < sizeof(version); split++) {
		thyme_usbmux_reset();
		assert(thyme_usbmux_feed(version, split, reply) == 0);
		assert(thyme_usbmux_feed(version + split, sizeof(version) - split, reply) == 20);
		assert(memcmp(reply, reply_version, sizeof(reply_version)) == 0);
	}
	thyme_usbmux_reset();
	assert(thyme_usbmux_feed(syn, sizeof(syn), reply) < 0);
	memcpy(combined, version, sizeof(version));
	memcpy(combined + sizeof(version), syn, sizeof(syn));
	assert(thyme_usbmux_feed(combined, sizeof(combined), reply) == 20);
	assert(memcmp(reply, reply_version, sizeof(reply_version)) == 0);
	assert(thyme_usbmux_feed(NULL, 0, reply) == 28);
	assert(memcmp(reply, reset, sizeof(reset)) == 0);
	assert(thyme_usbmux_feed(NULL, 0, reply) == 0);

	uint8_t bad[sizeof(syn)];
	memcpy(bad, syn, sizeof(bad));
	bad[20] = 0x40; /* TCP header shorter than 20 bytes */
	assert(thyme_usbmux_feed(bad, sizeof(bad), reply) < 0);
	memcpy(bad, syn, sizeof(bad));
	bad[7] = 7;
	assert(thyme_usbmux_feed(bad, sizeof(bad), reply) < 0);
	memcpy(bad, syn, sizeof(bad));
	bad[6] = 2; /* advertised wire length larger than 512 bytes */
	assert(thyme_usbmux_feed(bad, sizeof(bad), reply) < 0);
	assert(thyme_usbmux_feed(version, sizeof(version), reply) == 20);
	memcpy(bad, version, sizeof(version));
	bad[11] = 9;
	assert(thyme_usbmux_feed(bad, sizeof(version), reply) < 0);
	assert(thyme_usbmux_feed(syn, sizeof(syn), reply) == 28);
	thyme_usbmux_reset();
	assert(thyme_usbmux_feed(syn, sizeof(syn), reply) < 0);
	lockdown_mailbox(reply);
	large_record(reply);
	tls_upgrade(reply);
	service_admission(reply, THYME_DIAGNOSTICS_PORT, THYME_LOCKDOWN_DIAGNOSTICS, THYME_LOCKDOWN_OFFER_DIAGNOSTICS);
	service_admission(reply, THYME_AFC_PORT, THYME_LOCKDOWN_AFC, THYME_LOCKDOWN_OFFER_AFC);
	service_admission(reply, THYME_INSTALLATION_PORT, THYME_LOCKDOWN_INSTALLATION, THYME_LOCKDOWN_OFFER_INSTALLATION);
	service_admission(reply, THYME_SCREENSHOT_PORT, THYME_LOCKDOWN_SCREENSHOT, THYME_LOCKDOWN_OFFER_SCREENSHOT);
	service_admission(reply, THYME_SYSLOG_PORT, THYME_LOCKDOWN_SYSLOG, THYME_LOCKDOWN_OFFER_SYSLOG);
	concurrent_connections(reply);
	parallel_service_offers(reply);
	streamed_tls_response(reply);
	streamed_tls_upload(reply);
	puts("usbmux v1 replay passed (small and 32 KiB records, stale ACKs, closed ports, TLS upgrade, concurrent connections and streamed transfers)");
	return 0;
}
