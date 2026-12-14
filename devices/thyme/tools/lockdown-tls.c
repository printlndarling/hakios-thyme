/* Memory BIOs keep TLS entirely in the Lockdown daemon. The USB driver
 * carries the bytes and has no access to the session key. */
#include "lockdown-tls.h"

#include <limits.h>
#include <openssl/err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
log_tls_error(const char *stage, int ssl_err, long detail)
{
	static int count;
	if (count >= 64) return;
	count++;
	fprintf(stderr, "lockdown-tls: %s failed (ssl=%d detail=%ld)\n", stage, ssl_err, detail);
	if (access("/private/var/tmp/hakios-lockdown-autopair", F_OK) == 0) {
		FILE *f = fopen("/private/var/tmp/lockdown-usb.log", "a");
		if (f) {
			fprintf(f, "tls_err stage=%s ssl=%d detail=%ld\n", stage, ssl_err, detail);
			fclose(f);
		}
	}
}

static X509 *
decode_certificate(CFDataRef data)
{
	const unsigned char *cursor = CFDataGetBytePtr(data);
	return d2i_X509(NULL, &cursor, CFDataGetLength(data));
}

static int
verify_client(X509_STORE_CTX *store, void *client)
{
	if (X509_verify_cert(store) != 1) {
		log_tls_error("verify_client", 0, X509_STORE_CTX_get_error(store));
		return 0;
	}
	unsigned char approved[EVP_MAX_MD_SIZE], peer[EVP_MAX_MD_SIZE];
	unsigned int approved_size, peer_size;
	if (!X509_digest(client, EVP_sha256(), approved, &approved_size) ||
	    !X509_digest(X509_STORE_CTX_get0_cert(store), EVP_sha256(), peer, &peer_size) ||
	    approved_size != peer_size || CRYPTO_memcmp(approved, peer, peer_size) != 0) {
		X509_STORE_CTX_set_error(store, X509_V_ERR_CERT_REJECTED);
		return 0;
	}
	return 1;
}

void
lockdown_tls_clear(struct lockdown_tls *tls)
{
	SSL_free(tls->connection);
	X509_free(tls->client);
	if (tls->id) CFRelease(tls->id);
	if (tls->pairing) CFRelease(tls->pairing);
	if (tls->plaintext) {
		OPENSSL_cleanse(tls->plaintext, tls->plaintext_length);
		free(tls->plaintext);
	}
	tls->connection = NULL;
	tls->client = NULL;
	tls->id = NULL;
	tls->pairing = NULL;
	tls->plaintext = NULL;
	tls->plaintext_length = tls->plaintext_capacity = 0;
}

bool
lockdown_tls_start(struct lockdown_tls *tls, const struct lockdown_certificates *certs,
    CFArrayRef pairing, SecKeyRef key, size_t capacity)
{
	CFUUIDRef uuid = CFUUIDCreate(kCFAllocatorDefault);
	tls->id = uuid ? CFUUIDCreateString(kCFAllocatorDefault, uuid) : NULL;
	if (uuid) CFRelease(uuid);

	X509 *root = decode_certificate(certs->root);
	X509 *device = decode_certificate(certs->device);
	tls->client = decode_certificate(certs->client);
	tls->root_client = certs->root_client;
	CFDataRef key_data = key ? SecKeyCopyExternalRepresentation(key, NULL) : NULL;
	const unsigned char *cursor = key_data ? CFDataGetBytePtr(key_data) : NULL;
	EVP_PKEY *private_key = key_data ? d2i_AutoPrivateKey(NULL, &cursor, CFDataGetLength(key_data)) : NULL;
	if (key_data) CFRelease(key_data);

	const char *auto_env = getenv("HAKIOS_LOCKDOWN_AUTO_PAIR");
	bool allow_legacy = (auto_env && strcmp(auto_env, "1") == 0) ||
	    access("/private/var/tmp/hakios-lockdown-autopair", F_OK) == 0;
	int min_proto = allow_legacy ? TLS1_VERSION : TLS1_2_VERSION;
	SSL_CTX *context = SSL_CTX_new(TLS_server_method());
	if (context) {
		/* Match libimobiledevice client security level and tolerate RAM-boot clock skew. */
		SSL_CTX_set_security_level(context, 0);
		if (allow_legacy) {
			X509_VERIFY_PARAM_set_flags(SSL_CTX_get0_param(context), X509_V_FLAG_NO_CHECK_TIME);
		}
	}
	bool ready = tls->id && root && device && tls->client && private_key && context &&
	    SSL_CTX_set_min_proto_version(context, min_proto) == 1 &&
	    SSL_CTX_set_max_proto_version(context, TLS1_2_VERSION) == 1 &&
	    X509_STORE_add_cert(SSL_CTX_get_cert_store(context), root) == 1 &&
	    SSL_CTX_use_certificate(context, device) == 1 &&
	    SSL_CTX_use_PrivateKey(context, private_key) == 1 && SSL_CTX_check_private_key(context) == 1;
	EVP_PKEY_free(private_key);
	X509_free(device);
	X509_free(root);
	if (ready) {
		SSL_CTX_set_options(context, SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION);
		SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
		SSL_CTX_set_verify(context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
		SSL_CTX_set_cert_verify_callback(context, verify_client, tls->client);
		tls->connection = SSL_new(context);
	}
	SSL_CTX_free(context);

	BIO *input = tls->connection ? BIO_new(BIO_s_mem()) : NULL;
	BIO *output = tls->connection ? BIO_new(BIO_s_mem()) : NULL;
	tls->plaintext = tls->connection ? malloc(capacity) : NULL;
	if (!input || !output || !tls->plaintext) {
		BIO_free(input);
		BIO_free(output);
		lockdown_tls_clear(tls);
		return false;
	}
	tls->plaintext_capacity = capacity;
	tls->pairing = CFRetain(pairing);
	SSL_set_bio(tls->connection, input, output);
	SSL_set_accept_state(tls->connection);
	return true;
}

bool
lockdown_tls_receive(struct lockdown_tls *tls, const uint8_t *bytes, size_t length)
{
	SSL *connection = tls->connection;
	if (!connection || length > INT_MAX || BIO_write(SSL_get_rbio(connection), bytes, (int)length) != (int)length) {
		return false;
	}
	ERR_clear_error();
	if (!SSL_is_init_finished(connection)) {
		int result = SSL_do_handshake(connection);
		if (result != 1) {
			int err = SSL_get_error(connection, result);
			if (err != SSL_ERROR_WANT_READ) {
				log_tls_error("handshake", err, (long)ERR_peek_last_error());
			}
			return err == SSL_ERROR_WANT_READ;
		}
		return true;
	}
	for (;;) {
		size_t available = tls->plaintext_capacity - tls->plaintext_length, read_size = 0;
		if (!available) {
			/* More data would exceed the maximum decrypted request. */
			return SSL_pending(connection) == 0 &&
			    BIO_ctrl_pending(SSL_get_rbio(connection)) == 0;
		}
		int result = SSL_read_ex(connection, tls->plaintext + tls->plaintext_length, available, &read_size);
		if (result == 1) {
			tls->plaintext_length += read_size;
			continue;
		}
		int error = SSL_get_error(connection, result);
		if (error == SSL_ERROR_ZERO_RETURN) {
			SSL_shutdown(connection);
		} else if (error != SSL_ERROR_WANT_READ) {
			log_tls_error("read", error, (long)ERR_peek_last_error());
		}
		return error == SSL_ERROR_WANT_READ;
	}
}

size_t
lockdown_tls_pending(const struct lockdown_tls *tls)
{
	return tls->connection ? BIO_ctrl_pending(SSL_get_wbio(tls->connection)) : 0;
}

int
lockdown_tls_output(struct lockdown_tls *tls, uint8_t *output, size_t capacity)
{
	size_t pending = lockdown_tls_pending(tls);
	size_t count = pending < capacity ? pending : capacity;
	if (count > INT_MAX) return -1;
	if (!count) return 0;
	int read = BIO_read(SSL_get_wbio(tls->connection), output, (int)count);
	return read == (int)count ? read : -1;
}
