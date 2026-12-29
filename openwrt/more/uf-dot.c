// SPDX-License-Identifier: GPL-2.0-only
/* Encrypted DNS (DNS over TLS, RFC 7858). dnsmasq asks here, on this router
 * only, and one connection carries the questions to the chosen server.
 *
 * uf-dot ADDRESS NAME          the server, and the name that it must prove
 *
 * Questions come by UDP, and by TCP when an answer was too long for that.
 *
 * There is no way back to plain DNS: without the server there is no answer, so
 * nobody on the way can force the questions into the open. Until the clock is
 * set, the dates of the certificate do not count, because the clock itself
 * needs a name first. The program runs without rights.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <psa/crypto.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define PORT 5453
#define WAITING 256			/* Questions without an answer yet */
#define PATIENCE 8			/* Seconds for one answer, and for the greeting */
#define QUIET 25			/* Seconds after which an idle connection ends */
#define LONGEST 4096
#define GUESTS 16			/* TCP connections from dnsmasq at a time */
#ifndef ROOTS
#define ROOTS "/etc/ssl/certs/uf-wifi.crt"
#endif
#ifndef CLOCK
#define CLOCK "/tmp/uf-clock"
#endif
#ifndef SERVER_PORT
#define SERVER_PORT 853
#endif

static struct {
	struct sockaddr_in from;
	int guest;			/* Its TCP connection, or -1 for UDP */
	uint16_t id;			/* The number that dnsmasq gave it */
	time_t since;			/* 0 for an empty place */
} asked[WAITING];

static struct {
	int fd;				/* -1 for an empty place */
	time_t since;			/* The last sign of life */
	unsigned int filled;
	unsigned char text[2 + LONGEST];
} guests[GUESTS];

static mbedtls_ssl_config config;
static mbedtls_ssl_context tls;
static mbedtls_ssl_session ticket;
static int have_ticket, line = -1, waiting;
static time_t used, heard, failed;
static unsigned int faults;
static unsigned int timeouts;
static time_t replied;
static unsigned char answer[2 + 65535];
static unsigned int filled;

static time_t seconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + 1;
}

static int check_dates(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
	(void)ctx, (void)crt, (void)depth;
	if (access(CLOCK, F_OK))
		*flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);
	return 0;
}

static int send_some(void *ctx, const unsigned char *data, size_t n)
{
	ssize_t did = send(*(int *)ctx, data, n, MSG_NOSIGNAL);

	if (did >= 0)
		return did;
	return errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
}

static int read_some(void *ctx, unsigned char *data, size_t n)
{
	ssize_t did = recv(*(int *)ctx, data, n, 0);

	if (did >= 0)
		return did;
	return errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
}

static void hang_up(void)
{
	if (line < 0)
		return;
	mbedtls_ssl_close_notify(&tls);
	mbedtls_ssl_session_reset(&tls);
	close(line);
	line = -1;
	filled = 0;
}

/* Wait until the connection can go on, but not for long. */
static int ready(int events, time_t until)
{
	struct pollfd p = { .fd = line, .events = events };
	time_t left = until - seconds();

	return left > 0 && poll(&p, 1, left * 1000) > 0;
}

static int call(const char *address, const char *name)
{
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(SERVER_PORT) };
	time_t until = seconds() + PATIENCE;
	socklen_t size = sizeof(int);
	static int dated;
	int err = 0, on = 1;

	/* What was agreed before the clock was set proved no dates. */
	if (!dated && !access(CLOCK, F_OK)) {
		dated = 1;
		have_ticket = 0;
	}
	line = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (line < 0 || inet_pton(AF_INET, address, &to.sin_addr) != 1)
		return -1;
	setsockopt(line, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	if (connect(line, (void *)&to, sizeof(to)) && errno != EINPROGRESS)
		return -1;
	if (!ready(POLLOUT, until) || getsockopt(line, SOL_SOCKET, SO_ERROR, &err, &size) || err)
		return -1;
	if (have_ticket)
		mbedtls_ssl_set_session(&tls, &ticket);
	while ((err = mbedtls_ssl_handshake(&tls))) {
		if (err != MBEDTLS_ERR_SSL_WANT_READ && err != MBEDTLS_ERR_SSL_WANT_WRITE)
			break;
		if (!ready(err == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT, until))
			break;
	}
	if (err) {
		uint32_t wrong = mbedtls_ssl_get_verify_result(&tls);

		/* It may be the ticket that the server does not like. */
		have_ticket = 0;
		if (wrong && wrong != (uint32_t)-1 && !faults)
			syslog(LOG_WARNING, "%s did not prove its name (%x). No question was sent.", name, (unsigned int)wrong);
		return -1;
	}
	used = heard = seconds();
	return 0;
}

/* TLS 1.3 hands these out at any time, in the middle of a write too. The next
 * connection is then shorter.
 */
static int was_ticket(int result)
{
#ifdef MBEDTLS_SSL_SESSION_TICKETS
	if (result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
		mbedtls_ssl_session_free(&ticket);
		mbedtls_ssl_session_init(&ticket);
		have_ticket = !mbedtls_ssl_get_session(&tls, &ticket);
		return 1;
	}
#endif
	(void)result;
	return 0;
}

static int push(const unsigned char *data, unsigned int n)
{
	time_t until = seconds() + PATIENCE;

	while (n) {
		int did = mbedtls_ssl_write(&tls, data, n);

		if (did > 0) {
			data += did, n -= did;
			continue;
		}
		if (was_ticket(did))
			continue;
		if (did == MBEDTLS_ERR_SSL_WANT_READ || did == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (ready(did == MBEDTLS_ERR_SSL_WANT_READ ? POLLIN : POLLOUT, until))
				continue;
		}
		return -1;
	}
	return 0;
}

/* One question from dnsmasq, after two free bytes. Its number changes to the
 * place in our list. -1 if nobody will answer it.
 */
static int question(unsigned char *text, unsigned int n, const struct sockaddr_in *from, int guest,
		    const char *address, const char *name)
{
	static unsigned int next;
	time_t now = seconds();
	unsigned int place;
	uint16_t id;

	if (n < 12)
		return -1;
	for (place = 0; place < WAITING; place++, next++)
		if (!asked[next % WAITING].since)
			break;
	/* After a failure only one try in a few seconds. dnsmasq asks again. */
	if (place == WAITING || (line < 0 && faults && now - failed < (faults > 3 ? 5 : 1)))
		return -1;
	place = next++ % WAITING;
	memcpy(&id, text + 2, 2);
	text[0] = n >> 8, text[1] = n;
	text[2] = place >> 8, text[3] = place;
	/* The server may have ended an idle connection, so try a second one. */
	for (int i = 0; i < 2; i++) {
		if (line < 0 && call(address, name)) {
			hang_up();
			failed = seconds();
			if (++faults == 4 && timeouts < 4)
				syslog(LOG_WARNING, "%s does not answer. Names do not work until it does.", name);
			return -1;
		}
		if (!push(text, n + 2)) {
			if (from)
				asked[place].from = *from;
			asked[place].guest = guest;
			asked[place].id = id;
			asked[place].since = used = now;
			waiting++;
			return 0;
		}
		hang_up();
	}
	return -1;
}

static void datagram(int local, const char *address, const char *name)
{
	static unsigned char text[2 + LONGEST];
	struct sockaddr_in from;
	socklen_t size = sizeof(from);
	ssize_t n = recvfrom(local, text + 2, LONGEST, 0, (void *)&from, &size);

	if (n > 0 && from.sin_family == AF_INET)
		question(text, n, &from, -1, address, name);
}

static void leave(int guest)
{
	close(guests[guest].fd);
	guests[guest].fd = -1;
	for (int i = 0; i < WAITING; i++)
		if (asked[i].since && asked[i].guest == guest) {
			asked[i].since = 0;
			waiting--;
		}
}

static void welcome(int door)
{
	int fd = accept4(door, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);

	for (int i = 0; fd >= 0 && i < GUESTS; i++)
		if (guests[i].fd < 0) {
			guests[i].fd = fd;
			guests[i].since = seconds();
			guests[i].filled = 0;
			return;
		}
	if (fd >= 0)
		close(fd);
}

/* By TCP each question comes after its length. */
static void listen_to(int guest, const char *address, const char *name)
{
	unsigned char *text = guests[guest].text;
	unsigned int filled = guests[guest].filled, whole = filled < 2 ? 2 : 2 + (text[0] << 8 | text[1]);
	ssize_t did = recv(guests[guest].fd, text + filled, whole - filled, 0);

	if (did < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	guests[guest].since = seconds();
	guests[guest].filled = filled += did > 0 ? did : 0;
	if (did <= 0 || (filled == 2 && (text[0] << 8 | text[1]) > LONGEST)) {
		leave(guest);
		return;
	}
	if (filled <= 2 || filled < whole)
		return;
	guests[guest].filled = 0;
	if (question(text, filled - 2, NULL, guest, address, name))
		leave(guest);
}

/* A connection can accept every question and still give no answers.
 * Keep these reports separate from connection retry timing. */
static void expire_questions(time_t now)
{
	for (int i = 0; waiting && i < WAITING; i++) {
		if (!asked[i].since || now - asked[i].since <= PATIENCE)
			continue;
		if (asked[i].since >= replied && timeouts < 4 && ++timeouts == 4 && faults < 4)
			syslog(LOG_WARNING, "The encrypted name server timed out repeatedly.");
		if (line >= 0 && heard <= asked[i].since)
			hang_up();
		asked[i].since = 0;
		waiting--;
		if (asked[i].guest >= 0)
			leave(asked[i].guest);
	}
}

static void note_answer(void)
{
	if (faults > 3 || timeouts >= 4)
		syslog(LOG_NOTICE, "The encrypted name server answers again.");
	replied = heard;
	faults = timeouts = 0;
}

static void deliver(int local, unsigned int n)
{
	unsigned int place = answer[2] << 8 | answer[3];

	if (n < 12 || place >= WAITING || !asked[place].since)
		return;
	memcpy(answer + 2, &asked[place].id, 2);
	asked[place].since = 0;
	waiting--;
	if (asked[place].guest < 0)
		sendto(local, answer + 2, n, 0, (void *)&asked[place].from, sizeof(asked[place].from));
	/* Its buffer takes a whole answer, unless nobody reads there. */
	else if (send(guests[asked[place].guest].fd, answer, n + 2, MSG_NOSIGNAL) != (ssize_t)(n + 2))
		leave(asked[place].guest);
	else
		guests[asked[place].guest].since = seconds();
	note_answer();
}

/* Everything that has arrived. */
static void answers(int local)
{
	for (;;) {
		unsigned int whole = filled < 2 ? 2 : 2 + (answer[0] << 8 | answer[1]);
		int did = mbedtls_ssl_read(&tls, answer + filled, whole - filled);

		if (did == MBEDTLS_ERR_SSL_WANT_READ || did == MBEDTLS_ERR_SSL_WANT_WRITE)
			return;
		if (was_ticket(did))
			continue;
		if (did <= 0) {
			hang_up();
			return;
		}
		filled += did;
		used = heard = seconds();
		if (filled < 2 || filled < (unsigned int)(2 + (answer[0] << 8 | answer[1])))
			continue;
		deliver(local, filled - 2);
		filled = 0;
	}
}

static int setup(const char *name)
{
	static mbedtls_entropy_context entropy;
	static mbedtls_ctr_drbg_context random;
	static mbedtls_x509_crt roots;

	mbedtls_entropy_init(&entropy);
	mbedtls_ctr_drbg_init(&random);
	mbedtls_x509_crt_init(&roots);
	mbedtls_ssl_config_init(&config);
	mbedtls_ssl_init(&tls);
	mbedtls_ssl_session_init(&ticket);
	if (psa_crypto_init() != PSA_SUCCESS ||
	    mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy, NULL, 0) ||
	    mbedtls_x509_crt_parse_file(&roots, ROOTS) < 0 ||
	    mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))
		return -1;
	mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_chain(&config, &roots, NULL);
	mbedtls_ssl_conf_verify(&config, check_dates, NULL);
	mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &random);
#if defined(MBEDTLS_SSL_SESSION_TICKETS) && defined(MBEDTLS_SSL_PROTO_TLS1_3) && MBEDTLS_VERSION_NUMBER >= 0x03060100
	mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(&config, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED);
#endif
	if (mbedtls_ssl_setup(&tls, &config) || mbedtls_ssl_set_hostname(&tls, name))
		return -1;
	mbedtls_ssl_set_bio(&tls, &line, send_some, read_some, NULL);
	return 0;
}

int main(int argc, char **argv)
{
	struct sockaddr_in here = { .sin_family = AF_INET, .sin_port = htons(PORT) };
	int local, door, on = 1;

	if (argc != 3) {
		fputs("Usage: uf-dot ADDRESS NAME\n", stderr);
		return 2;
	}
	openlog("uf-dot", 0, LOG_DAEMON);
	signal(SIGPIPE, SIG_IGN);
	here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	local = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (local < 0 || setsockopt(local, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) ||
	    bind(local, (void *)&here, sizeof(here)) ||
	    (door = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) < 0 ||
	    setsockopt(door, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) ||
	    bind(door, (void *)&here, sizeof(here)) || listen(door, GUESTS) || setup(argv[2])) {
		syslog(LOG_ERR, "The encrypted name server did not start.");
		return 1;
	}
	for (int i = 0; i < GUESTS; i++)
		guests[i].fd = -1;
	for (;;) {
		struct pollfd p[3 + GUESTS] = { { .fd = local, .events = POLLIN }, { .fd = line, .events = POLLIN }, { .fd = door, .events = POLLIN } };
		int busy = line >= 0 || waiting;
		time_t now;

		for (int i = 0; i < GUESTS; i++) {
			p[3 + i] = (struct pollfd){ .fd = guests[i].fd, .events = POLLIN };
			busy |= guests[i].fd >= 0;
		}
		/* Nothing to watch over while no connection is open. */
		if (poll(p, 3 + GUESTS, busy ? 1000 : -1) < 0) {
			if (errno != EINTR)
				return 1;
			continue;
		}
		if (line >= 0 && p[1].revents)
			answers(local);
		if (p[0].revents & POLLIN)
			datagram(local, argv[1], argv[2]);
		for (int i = 0; i < GUESTS; i++)
			if (guests[i].fd >= 0 && guests[i].fd == p[3 + i].fd && p[3 + i].revents)
				listen_to(i, argv[1], argv[2]);
		if (p[2].revents & POLLIN)
			welcome(door);
		now = seconds();
		for (int i = 0; i < GUESTS; i++)
			if (guests[i].fd >= 0 && now - guests[i].since > QUIET)
				leave(i);
		expire_questions(now);
		if (line >= 0 && !waiting && now - used > QUIET)
			hang_up();
	}
}
