/**
 * WinPR: Windows Portable Runtime
 * The system's openssl.cnf with a line that only the distribution's OpenSSL knows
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

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/provider.h>
#include <openssl/ssl.h>

#include <winpr/crypto.h>
#include <winpr/ssl.h>

#if defined(OPENSSL_VERSION_MAJOR) && (OPENSSL_VERSION_MAJOR >= 3)

/* openSUSE's file in short. TLS 1.3 alone, to see that the administrator's rules count */
#define HEAD                                         \
	"openssl_conf = openssl_init\n"                  \
	"config_diagnostics = %s\n"                      \
	"[openssl_init]\n"                               \
	"providers = provider_sect\n"                    \
	"ssl_conf = ssl_module\n"                        \
	"alg_section = evp_properties\n"                 \
	"[evp_properties]\n"                             \
	"%s"                                             \
	"[provider_sect]\ndefault = default_sect\n"      \
	"[default_sect]\nactivate = 1\n"                 \
	"[ssl_module]\nsystem_default = crypto_policy\n" \
	"[crypto_policy]\nMinProtocol = TLSv1.3\n%s"

#define UNKNOWN "winpr-test-unknown = yes\n"

/* a server's clients and an app's connection have threads of their own */
static void* min_protocol(void* arg)
{
	long* version = (long*)arg;
	SSL_CTX* ctx = SSL_CTX_new(TLS_method());
	*version = ctx ? SSL_CTX_get_min_proto_version(ctx) : -1;
	SSL_CTX_free(ctx);
	return nullptr;
}

/* in a process of its own: OpenSSL reads its settings once
 * @return 0 as expected, 1 not, 2 the test itself failed */
static int run(const char* strict, const char* algorithms, const char* tls, long expected,
               BOOL onlyDefault)
{
	char path[] = "/tmp/TestSslConfig.XXXXXX";
	const int fd = mkstemp(path);
	FILE* fp = (fd >= 0) ? fdopen(fd, "w") : nullptr;
	if (!fp)
		return 2;
	(void)fprintf(fp, HEAD, strict, algorithms, tls);
	if ((fclose(fp) != 0) || (setenv("OPENSSL_CONF", path, 1) != 0))
		return 2;

	/* the order of a server and of a client */
	char random[8];
	const int rc = winpr_RAND(random, sizeof(random));
	(void)winpr_InitializeSSL(WINPR_SSL_INIT_DEFAULT);
	(void)unlink(path);

	long version = -2;
	pthread_t thread;
	if ((rc < 0) || (pthread_create(&thread, nullptr, min_protocol, &version) != 0))
		return 2;
	(void)pthread_join(thread, nullptr);
	/* default_properties = provider=default: MD4 is the legacy provider's, where that is there */
	EVP_MD* md4 = EVP_MD_fetch(nullptr, "MD4", nullptr);
	const BOOL has = (md4 != nullptr);
	EVP_MD_free(md4);
	if ((version == expected) &&
	    ((has != onlyDefault) || (OSSL_PROVIDER_available(nullptr, "legacy") != 1)))
		return 0;
	(void)fprintf(stderr, "min protocol %ld (expected %ld), MD4 %d\n", version, expected, has);
	return 1;
}

static int check(const char* what, const char* strict, const char* algorithms, const char* tls,
                 long expected, BOOL onlyDefault)
{
	(void)fflush(nullptr);
	const pid_t pid = fork();
	if (pid == 0)
		_exit(run(strict, algorithms, tls, expected, onlyDefault));
	int status = -1;
	if ((pid > 0) && (waitpid(pid, &status, 0) == pid) && WIFEXITED(status) &&
	    (WEXITSTATUS(status) == 0))
		return 0;
	(void)fprintf(stderr, "FAIL: %s\n", what);
	return 1;
}

int TestSslConfig(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	int failed = 0;
	failed += check("nothing unknown", "1", "", "", TLS1_3_VERSION, FALSE);
	failed += check("an unknown line, not strict", "0", UNKNOWN, "", TLS1_3_VERSION, FALSE);
	failed += check("an unknown line, strict: openSUSE", "1", UNKNOWN, "", TLS1_3_VERSION, FALSE);
	failed += check("the lines after it count too", "1",
	                UNKNOWN "default_properties = provider=default\n", "", TLS1_3_VERSION, TRUE);
	failed += check("another error stays fatal", "1", UNKNOWN, "NoSuchCommand = 1\n", -1, FALSE);
	return failed;
}
#else
int TestSslConfig(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	return 0;
}
#endif
