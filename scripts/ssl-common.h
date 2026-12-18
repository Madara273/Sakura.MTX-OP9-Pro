/* SPDX-License-Identifier: LGPL-2.1+ */
/*
 * SSL helper functions shared by sign-file and extract-cert.
 */

static void drain_openssl_errors(int l, int silent)
{
	const char *file;
	char buf[120];
	int e, line;

	if (ERR_peek_error() == 0)
		return;
	if (!silent)
		fprintf(stderr, "At main.c:%d:\n", l);

	while ((e = ERR_peek_error_line(&file, &line))) {
		ERR_error_string(e, buf);
		if (!silent)
			fprintf(stderr, "- SSL %s: %s:%d\n", buf, file, line);
		ERR_get_error();
	}
}

#define ERR(cond, fmt, ...)				\
	do {						\
		bool __cond = (cond);			\
		drain_openssl_errors(__LINE__, 0);	\
		if (__cond) {				\
			errx(1, fmt, ## __VA_ARGS__);	\
		}					\
	} while (0)

static inline int pem_pw_cb(char *buf, int len, int rwflag, void *data)
{
	const char **pass = data;
	int pwlen;

	if (!*pass)
		return -1;

	pwlen = strlen(*pass);
	if (pwlen >= len)
		return -1;

	memcpy(buf, *pass, pwlen + 1);
	/* If it's wrong, don't keep trying it. */
	*pass = NULL;

	return pwlen;
}

#ifdef USE_PKCS11_PROVIDER
#include <openssl/ui.h>

static OSSL_STORE_CTX *open_pkcs11_store(const char *uri, const char **pin,
				       UI_METHOD **ui_method)
{
	OSSL_STORE_CTX *store;

	/* Prefer software digests before registering the token's algorithms. */
	ERR(!OSSL_PROVIDER_try_load(NULL, "default", true),
	    "OSSL_PROVIDER_try_load(default)");
	ERR(!OSSL_PROVIDER_try_load(NULL, "pkcs11", true),
	    "OSSL_PROVIDER_try_load(pkcs11)");

	if (*pin) {
		*ui_method = UI_UTIL_wrap_read_pem_callback(pem_pw_cb, 0);
		ERR(!*ui_method, "UI_UTIL_wrap_read_pem_callback");
	}

	store = OSSL_STORE_open(uri, *ui_method, pin, NULL, NULL);
	ERR(!store, "OSSL_STORE_open");
	return store;
}
#endif
