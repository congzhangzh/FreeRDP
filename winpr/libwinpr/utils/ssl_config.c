/**
 * WinPR: Windows Portable Runtime
 * The system's OpenSSL settings, written for another OpenSSL than ours
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <winpr/config.h>

#include "ssl_config.h"

#ifdef WITH_OPENSSL

#include <stdio.h>
#include <string.h>

#include <openssl/opensslv.h>

#if defined(OPENSSL_VERSION_MAJOR) && (OPENSSL_VERSION_MAJOR >= 3) && \
    !defined(LIBRESSL_VERSION_NUMBER)

#include <openssl/bio.h>
#include <openssl/conf.h>
#include <openssl/crypto.h>
#include <openssl/err.h>

/* the sections added to the file's, with names nobody else has */
#define INIT_SECTION "winpr_init"
#define ALG_SECTION "winpr_algorithms"

/* the system's file and then text: a later line wins over an earlier one of the same name. One
 * load of both, OpenSSL has no second one into the same CONF */
static CONF* settings(OSSL_LIB_CTX* ctx, const char* text)
{
	char* file = CONF_get1_default_config_file();
	CONF* conf = NCONF_new_ex(ctx, NULL);
	BIO* bio = BIO_new(BIO_s_mem());
	const int ok = file && conf && bio && (file[0] != '\0') &&
	               (BIO_printf(bio, ".include = %s\n[default]\n%s", file, text) > 0) &&
	               (NCONF_load_bio(conf, bio, NULL) > 0);

	BIO_free(bio);
	OPENSSL_free(file);
	if (ok)
		return conf;
	NCONF_free(conf);
	return NULL;
}

/* whether this OpenSSL takes the file's alg_section: tried in a context of its own */
static int known(const char* section)
{
	char text[512];
	const int len = snprintf(text, sizeof(text),
	                         "openssl_conf = " INIT_SECTION "\nconfig_diagnostics = 1\n"
	                         "[" INIT_SECTION "]\nalg_section = %s\n",
	                         section);
	if ((len < 0) || ((size_t)len >= sizeof(text)))
		return 1;

	OSSL_LIB_CTX* ctx = OSSL_LIB_CTX_new();
	CONF* conf = ctx ? settings(ctx, text) : NULL;
	const int ok = !conf || (CONF_modules_load(conf, NULL, 0) > 0);
	NCONF_free(conf);
	OSSL_LIB_CTX_free(ctx);
	return ok;
}

/* The file's alg_section with OpenSSL's own two settings, the ones of alg_module_init()
 * @return the lines left out */
static size_t without_unknown(const CONF* conf, const char* init, const char* section, char* text,
                              size_t textSize, char* leftOut, size_t size)
{
	size_t count = 0;
	size_t used = 0;
	const STACK_OF(CONF_VALUE)* lines = NCONF_get_section(conf, section);
	int len =
	    snprintf(text, textSize, "[%s]\nalg_section = " ALG_SECTION "\n[" ALG_SECTION "]\n", init);

	for (int x = 0; x < sk_CONF_VALUE_num(lines); x++)
	{
		const CONF_VALUE* line = sk_CONF_VALUE_value(lines, x);
		const int ours = (strcmp(line->name, "fips_mode") == 0) ||
		                 (strcmp(line->name, "default_properties") == 0);
		if (ours && (len > 0) && ((size_t)len < textSize))
		{
			const int more = snprintf(text + len, textSize - (size_t)len, "%s = ${%s::%s}\n",
			                          line->name, section, line->name);
			len = (more < 0) ? more : (len + more);
		}
		if (ours)
			continue;
		count++;
		if (used < size)
		{
			const int more = snprintf(leftOut + used, size - used, "%s%s = %s",
			                          (used > 0) ? ", " : "", line->name, line->value);
			used += (more > 0) ? (size_t)more : 0;
		}
	}
	if ((len > 0) && ((size_t)len < textSize))
		return count;
	leftOut[0] = '\0';
	return 0;
}

int winpr_ssl_config_load(char* leftOut, size_t size)
{
	int rc = 1;
	long strict = 0;
	char text[1024];

	leftOut[0] = '\0';
	ERR_set_mark();
	CONF* conf = settings(NULL, "");
	const char* init = conf ? NCONF_get_string(conf, NULL, "openssl_conf") : NULL;
	const char* section = init ? NCONF_get_string(conf, init, "alg_section") : NULL;
	if (section && (NCONF_get_number_e(conf, NULL, "config_diagnostics", &strict) > 0) &&
	    (strict > 0) && !known(section) &&
	    (without_unknown(conf, init, section, text, sizeof(text), leftOut, size) > 0))
	{
		NCONF_free(conf);
		conf = settings(NULL, text);
		ERR_pop_to_mark();
		ERR_set_mark();
		rc = conf && (OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, NULL) == 1) &&
		     (CONF_modules_load(conf, NULL, 0) > 0);
	}
	NCONF_free(conf);
	if (rc)
		ERR_pop_to_mark();
	else
		ERR_clear_last_mark();
	return rc;
}

#else

int winpr_ssl_config_load(char* leftOut, size_t size)
{
	(void)size;
	leftOut[0] = '\0';
	return 1;
}

#endif

#endif
