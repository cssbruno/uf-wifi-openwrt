/* SPDX-License-Identifier: GPL-2.0-only */
/* LAN client for the isolated RAM guest. Use only the packaged static
 * LuCI entry page and the ephemeral test certificate. No CGI or login. */
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509v3.h>

static unsigned long long lan_https(struct in_addr server, struct in_addr client)
{
	static const char request[] = "GET /index.html HTTP/1.0\r\nHost: uf-wifi-ram\r\nConnection: close\r\n\r\n";
	struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr = server, .sin_port = htons(443) };
	struct timeval timeout = { .tv_sec = 5 };
	struct uf_route_path route;
	char page[2048], response[8192], *body = NULL;
	FILE *file;
	SSL_CTX *ctx;
	X509 *cert;
	SSL *tls;
	size_t size, used = 0;
	int fd, n;

	CHECK(if_nametoindex("uflan0") && !if_nametoindex("pon0") && !if_nametoindex("ufpeer0"));
	CHECK(!uf_route_lookup(server, 1, &route) && route.index == if_nametoindex("uflan0") &&
	      route.source.s_addr == client.s_addr && !route.gateway.s_addr);
	file = fopen("/www/index.html", "rb");
	CHECK(file);
	size = fread(page, 1, sizeof(page)-1, file);
	CHECK(size && feof(file) && !ferror(file) && !fclose(file));
	page[size] = 0;
	CHECK(strstr(page, "cgi-bin/luci/"));
	file = fopen("/tmp/lan.crt", "rb");
	CHECK(file);
	cert = d2i_X509_fp(file, NULL);
	CHECK(cert && !fclose(file));
	ctx = SSL_CTX_new(TLS_client_method());
	CHECK(ctx && SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION));
	SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
	CHECK(X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), cert) == 1);
	X509_free(cert);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(fd >= 0 && !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) &&
	      !setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));
	CHECK(!connect(fd, (struct sockaddr *)&address, sizeof(address)));
	tls = SSL_new(ctx);
	CHECK(tls && SSL_set_fd(tls, fd) && SSL_set_tlsext_host_name(tls, "uf-wifi-ram") &&
	      X509_VERIFY_PARAM_set1_host(SSL_get0_param(tls), "uf-wifi-ram", 0));
	if (SSL_connect(tls) != 1) {
		fprintf(stderr, "LAN certificate: %s\n", X509_verify_cert_error_string(SSL_get_verify_result(tls)));
		ERR_print_errors_fp(stderr);
		CHECK(0);
	}
	CHECK(SSL_get_verify_result(tls) == X509_V_OK);
	CHECK(SSL_write(tls, request, sizeof(request)-1) == (int)sizeof(request)-1);
	do {
		CHECK(used < sizeof(response)-1);
		n = SSL_read(tls, response+used, sizeof(response)-used-1);
		CHECK(n > 0);
		used += n;
		response[used] = 0;
		if (used >= 13 && strncmp(response, "HTTP/1.0 200 ", 13) &&
		    strncmp(response, "HTTP/1.1 200 ", 13)) {
			fprintf(stderr, "LAN HTTP status: %.12s\n", response);
			CHECK(0);
		}
		body = strstr(response, "\r\n\r\n");
	} while (!body || used < (size_t)(body+4-response) + size);
	CHECK(used == (size_t)(body+4-response) + size && !memcmp(body+4, page, size));
	/* Connection: close delimits the body, even across TLS records. */
	CHECK(SSL_read(tls, response, 1) == 0);
	SSL_shutdown(tls);
	SSL_free(tls);
	SSL_CTX_free(ctx);
	close(fd);
	return clock_ns();
}
