/* The server's certificate and its key (shadow_cert_pair.c): made together, one pair however many
 * servers start at the same moment, and never one that doesn't belong together. What is there is
 * never written over, moved or removed. */

#include <stdio.h>
#include <string.h>

#include <winpr/wtypes.h>

#include "../shadow_cert_pair.h"

#if !defined(_WIN32) && defined(TEST_SHADOW_OPENSSL)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#define STARTS 4
#define ROUNDS 6
#define OLD_ROUNDS 20 /* a round ends well only by chance, twenty in a row practically never */

static int failures = 0;

static void check(const char* what, BOOL ok)
{
	if (ok)
		return;
	(void)fprintf(stderr, "FAIL: %s\n", what);
	failures++;
}

static void pause_ms(long ms)
{
	struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
	while ((nanosleep(&ts, &ts) != 0) && (errno == EINTR))
		;
}

/* ---- pairs ---- */

static EVP_PKEY* new_key(int type)
{
	EVP_PKEY* key = nullptr;
	EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(type, nullptr);
	if (ctx && (EVP_PKEY_keygen_init(ctx) == 1) &&
	    ((type != EVP_PKEY_RSA) || (EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048) == 1)) &&
	    ((type != EVP_PKEY_EC) ||
	     (EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1) == 1)))
		(void)EVP_PKEY_keygen(ctx, &key);
	EVP_PKEY_CTX_free(ctx);
	return key;
}

static X509* new_cert(EVP_PKEY* key)
{
	X509* x = X509_new();
	X509_NAME* name = X509_NAME_new();
	const BOOL ok = x && name &&
	                (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
	                                            (const unsigned char*)"test", -1, -1, 0) == 1) &&
	                (X509_set_version(x, 2) == 1) &&
	                (ASN1_INTEGER_set(X509_get_serialNumber(x), 1) == 1) &&
	                X509_gmtime_adj(X509_getm_notBefore(x), 0) &&
	                X509_gmtime_adj(X509_getm_notAfter(x), 3600) &&
	                (X509_set_subject_name(x, name) == 1) && (X509_set_issuer_name(x, name) == 1) &&
	                (X509_set_pubkey(x, key) == 1) && (X509_sign(x, key, EVP_sha256()) > 0);
	X509_NAME_free(name);
	if (ok)
		return x;
	X509_free(x);
	return nullptr;
}

/* "w" as makecert opens its files: what is there is written over */
static BOOL write_crt(const char* path, X509* x)
{
	FILE* fp = fopen(path, "w");
	const BOOL ok = fp && (PEM_write_X509(fp, x) == 1);
	return fp && (fclose(fp) == 0) && ok;
}

static BOOL write_key(const char* path, EVP_PKEY* key, const char* password)
{
	FILE* fp = fopen(path, "w");
	const BOOL ok =
	    fp && (PEM_write_PrivateKey(fp, key, password ? EVP_aes_256_cbc() : nullptr, nullptr, 0,
	                                nullptr, (void*)(uintptr_t)password) == 1);
	return fp && (fclose(fp) == 0) && ok;
}

/* ---- a folder per case ---- */

static char root[512];
static char dir[600];
static char crt[700];
static char key[700];

static void path_in(char* out, size_t size, const char* folder, const char* name)
{
	(void)snprintf(out, size, "%s/%s", folder, name);
}

static void folder_new(const char* name)
{
	path_in(dir, sizeof(dir), root, name);
	check("make a folder", mkdir(dir, 0700) == 0);
	path_in(crt, sizeof(crt), dir, SHADOW_CERT_PAIR_CRT);
	path_in(key, sizeof(key), dir, SHADOW_CERT_PAIR_KEY);
}

/* removes the test's own folder and what is in it */
static void folder_remove(const char* folder)
{
	DIR* d = opendir(folder);
	if (!d)
		return;
	for (struct dirent* e = readdir(d); e; e = readdir(d))
	{
		if ((strcmp(e->d_name, ".") == 0) || (strcmp(e->d_name, "..") == 0))
			continue;
		char sub[1000];
		struct stat st = { 0 };
		path_in(sub, sizeof(sub), folder, e->d_name);
		if ((lstat(sub, &st) == 0) && S_ISDIR(st.st_mode))
			folder_remove(sub);
		else
			(void)unlink(sub);
	}
	(void)closedir(d);
	(void)rmdir(folder);
}

/* how many names are in dir beside the pair and the lock */
static int others(void)
{
	int count = 0;
	DIR* d = opendir(dir);
	if (!d)
		return -1;
	for (struct dirent* e = readdir(d); e; e = readdir(d))
	{
		const char* n = e->d_name;
		if ((strcmp(n, ".") != 0) && (strcmp(n, "..") != 0) && (strcmp(n, ".lock") != 0) &&
		    (strcmp(n, SHADOW_CERT_PAIR_CRT) != 0) && (strcmp(n, SHADOW_CERT_PAIR_KEY) != 0))
			count++;
	}
	(void)closedir(d);
	return count;
}

typedef struct
{
	BOOL there;
	struct stat st;
	size_t length;
	char text[16384];
} Seen;

static void look(const char* path, Seen* seen)
{
	memset(seen, 0, sizeof(*seen));
	seen->there = lstat(path, &seen->st) == 0;
	FILE* fp = fopen(path, "r");
	if (!fp)
		return;
	seen->length = fread(seen->text, 1, sizeof(seen->text), fp);
	(void)fclose(fp);
}

/* byte for byte the same file, never written since */
static BOOL same(const char* path, const Seen* before)
{
	static Seen now;
	look(path, &now);
	return (now.there == before->there) && (now.st.st_ino == before->st.st_ino) &&
	       (now.st.st_size == before->st.st_size) && (now.length == before->length) &&
	       (now.st.st_mtim.tv_sec == before->st.st_mtim.tv_sec) &&
	       (now.st.st_mtim.tv_nsec == before->st.st_mtim.tv_nsec) &&
	       (memcmp(now.text, before->text, now.length) == 0);
}

/* ---- what makes a pair ---- */

typedef struct
{
	EVP_PKEY* key;
	X509* cert;
	BOOL fail;
	long betweenMs;
	BOOL dieBetween;
} Maker;

static BOOL make(const char* folder, void* arg)
{
	const Maker* m = arg;
	char path[800];
	path_in(path, sizeof(path), folder, SHADOW_CERT_PAIR_CRT);
	if (!write_crt(path, m->cert) || m->fail)
		return FALSE;
	path_in(path, sizeof(path), folder, SHADOW_CERT_PAIR_KEY);
	return write_key(path, m->key, nullptr);
}

static void between(void* arg)
{
	const Maker* m = arg;
	if (m->dieBetween)
		_exit(9);
	pause_ms(m->betweenMs);
}

static SHADOW_CERT_PAIR_CODE ensure(Maker* m, UINT32 waitMs, BOOL noLock)
{
	const SHADOW_CERT_PAIR_MAKER maker = {
		.make = make, .arg = m, .waitMs = waitMs, .between = between, .noLock = noLock
	};
	SHADOW_CERT_PAIR pair;
	shadow_cert_pair_ensure(dir, m ? &maker : nullptr, &pair);
	return pair.code;
}

/* a refusal: this code, a sentence that has these words, and both files as they were */
static void refused(const char* what, Maker* m, SHADOW_CERT_PAIR_CODE code, const char* words)
{
	static Seen c, k;
	SHADOW_CERT_PAIR pair;
	char text[2048] = { 0 };
	const SHADOW_CERT_PAIR_MAKER maker = { .make = make, .arg = m, .waitMs = 300 };

	look(crt, &c);
	look(key, &k);
	shadow_cert_pair_ensure(dir, &maker, &pair);
	const BOOL said = shadow_cert_pair_text(dir, &pair, text, sizeof(text));
	if ((pair.code != code) || !said || !strstr(text, words) || !strstr(text, dir) ||
	    !same(crt, &c) || !same(key, &k) || (others() != 0))
	{
		(void)fprintf(stderr, "FAIL: %s: code %d, expected %d, \"%s\", files %s, %d left over\n",
		              what, (int)pair.code, (int)code, text,
		              (same(crt, &c) && same(key, &k)) ? "untouched" : "CHANGED", others());
		failures++;
	}
}

/* ---- several starts at one moment, each its own process ---- */

typedef int (*Start)(int number, Maker* m);

/* A copy of the rule before shadow_cert_pair.c, not that server itself: a new pair of its own, and
 * from it only the file that is missing. A pause is put in between its two files, a different one
 * for each start: without it the fault is rare. */
static int start_old(int number, Maker* m)
{
	if (access(crt, F_OK) != 0)
	{
		if (!write_crt(crt, m->cert))
			return 1;
	}
	pause_ms(20L * number);
	if (access(key, F_OK) != 0)
	{
		if (!write_key(key, m->key, nullptr))
			return 1;
	}
	return 0;
}

static int start_new(WINPR_ATTR_UNUSED int number, Maker* m)
{
	return (ensure(m, 10000, FALSE) == SHADOW_CERT_PAIR_OK) ? 0 : 1;
}

static int start_new_no_lock(WINPR_ATTR_UNUSED int number, Maker* m)
{
	return (ensure(m, 10000, TRUE) == SHADOW_CERT_PAIR_OK) ? 0 : 1;
}

/* TRUE when every start said that it has its pair */
static BOOL together(Start start, Maker makers[STARTS])
{
	volatile int* go =
	    mmap(nullptr, 2 * sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	pid_t pids[STARTS] = { 0 };
	BOOL ok = TRUE;
	if (go == MAP_FAILED)
		return FALSE;
	for (int x = 0; x < STARTS; x++)
	{
		pids[x] = fork();
		if (pids[x] == 0)
		{
			(void)__sync_add_and_fetch(&go[0], 1);
			while (go[1] == 0)
				;
			_exit(start(x, &makers[x]));
		}
		if (pids[x] < 0)
			ok = FALSE;
	}
	while (ok && (go[0] < STARTS))
		pause_ms(1);
	go[1] = 1;
	for (int x = 0; x < STARTS; x++)
	{
		int status = 0;
		if (pids[x] <= 0)
			continue;
		if ((waitpid(pids[x], &status, 0) != pids[x]) || !WIFEXITED(status) ||
		    (WEXITSTATUS(status) != 0))
			ok = FALSE;
	}
	(void)munmap((void*)(uintptr_t)go, 2 * sizeof(int));
	return ok;
}

static void test_together(Maker makers[STARTS])
{
	char name[32];
	int bad = 0;
	int round = 0;

	/* the control: without the repair this very test finds pairs that don't belong together */
	for (; (round < OLD_ROUNDS) && (bad == 0); round++)
	{
		(void)snprintf(name, sizeof(name), "old-%d", round);
		folder_new(name);
		(void)together(start_old, makers);
		if (ensure(nullptr, 0, FALSE) == SHADOW_CERT_PAIR_MISMATCH)
			bad++;
	}
	printf("a copy of the old rule, with a pause put in: a wrong pair in round %d of at most %d\n",
	       round, OLD_ROUNDS);
	check("the control finds the fault of the old rule", bad > 0);

	for (int x = 0; x < STARTS; x++)
		makers[x].betweenMs = 40;
	for (round = 0; round < ROUNDS; round++)
	{
		(void)snprintf(name, sizeof(name), "new-%d", round);
		folder_new(name);
		check("each start has its pair", together(start_new, makers));
		check("one pair for all", ensure(nullptr, 0, FALSE) == SHADOW_CERT_PAIR_OK);
		check("nothing is left over", others() == 0);

		(void)snprintf(name, sizeof(name), "nolock-%d", round);
		folder_new(name);
		check("each start has its pair, without a lock", together(start_new_no_lock, makers));
		check("one pair for all, without a lock", ensure(nullptr, 0, FALSE) == SHADOW_CERT_PAIR_OK);
		check("nothing is left over, without a lock", others() == 0);
	}
	for (int x = 0; x < STARTS; x++)
		makers[x].betweenMs = 0;
}

/* ---- one start ---- */

static void test_first(Maker* m)
{
	struct stat st = { 0 };
	static Seen c, k;

	folder_new("first");
	check("nothing is there", ensure(nullptr, 0, FALSE) == SHADOW_CERT_PAIR_NONE);
	check("a look writes nothing", access(crt, F_OK) != 0);
	check("a first start makes the pair", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_OK);
	check("the key is its user's only",
	      (lstat(key, &st) == 0) && S_ISREG(st.st_mode) && ((st.st_mode & 0777) == 0600));
	check("nothing is left over", others() == 0);
	look(crt, &c);
	look(key, &k);
	check("the next start takes it", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_OK);
	check("and leaves it as it is", same(crt, &c) && same(key, &k));

	folder_new("fails");
	m->fail = TRUE;
	check("a pair that can't be made", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_FAILED);
	m->fail = FALSE;
	check("leaves no file", (access(crt, F_OK) != 0) && (access(key, F_OK) != 0));
	check("and nothing aside", others() == 0);
}

static void test_refused(Maker* m, Maker* other)
{
	folder_new("no-crt");
	check("write", write_key(key, other->key, nullptr));
	refused("the certificate is missing", m, SHADOW_CERT_PAIR_NO_CRT, "is missing, but its key");

	folder_new("no-key");
	check("write", write_crt(crt, other->cert));
	refused("the key is missing", m, SHADOW_CERT_PAIR_NO_KEY, "is missing, but its certificate");

	folder_new("wrong-key");
	check("write", write_crt(crt, m->cert) && write_key(key, other->key, nullptr));
	refused("another certificate's key", m, SHADOW_CERT_PAIR_MISMATCH, "don't belong together");

	folder_new("password");
	check("write", write_crt(crt, m->cert) && write_key(key, m->key, "secret"));
	refused("a key with a password", m, SHADOW_CERT_PAIR_KEY_PASSWORD, "needs a password");

	folder_new("no-pem-crt");
	check("write", write_key(crt, m->key, nullptr) && write_key(key, m->key, nullptr));
	refused("no certificate in it", m, SHADOW_CERT_PAIR_CRT_INVALID, "no certificate");

	folder_new("no-pem-key");
	check("write", write_crt(crt, m->cert) && write_crt(key, m->cert));
	refused("no key in it", m, SHADOW_CERT_PAIR_KEY_INVALID, "no key");

	/* links to nowhere are there, and are never written through */
	folder_new("links");
	check("link", (symlink("nowhere.crt", crt) == 0) && (symlink("nowhere.key", key) == 0));
	refused("links to nowhere", m, SHADOW_CERT_PAIR_CRT_CLOSED, "can't read it (");

	if (geteuid() != 0) /* root reads every file */
	{
		folder_new("closed-crt");
		check("write", write_crt(crt, m->cert) && write_key(key, m->key, nullptr));
		check("close", chmod(crt, 0) == 0);
		refused("a certificate that can't be read", m, SHADOW_CERT_PAIR_CRT_CLOSED,
		        "can't read it (Permission denied)");
		folder_new("closed-key");
		check("write", write_crt(crt, m->cert) && write_key(key, m->key, nullptr));
		check("close", chmod(key, 0) == 0);
		refused("a key that can't be read", m, SHADOW_CERT_PAIR_KEY_CLOSED,
		        "can't read it (Permission denied)");
	}
}

/* the owner's own pair, not RSA: taken as it is */
static void test_own(Maker* m)
{
	static Seen c, k;
	EVP_PKEY* own = new_key(EVP_PKEY_EC);
	X509* cert = own ? new_cert(own) : nullptr;

	folder_new("own");
	check("write", cert && write_crt(crt, cert) && write_key(key, own, nullptr));
	look(crt, &c);
	look(key, &k);
	check("an own pair is accepted", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_OK);
	check("and untouched", same(crt, &c) && same(key, &k));
	X509_free(cert);
	EVP_PKEY_free(own);
}

/* a start that dies, and one that takes too long */
static void test_lock(Maker* m)
{
	int status = 0;
	folder_new("dies");
	m->dieBetween = TRUE;
	pid_t pid = fork();
	if (pid == 0)
		_exit((int)ensure(m, 300, FALSE));
	m->dieBetween = FALSE;
	check("a start dies between the two files",
	      (waitpid(pid, &status, 0) == pid) && WIFEXITED(status) && (WEXITSTATUS(status) == 9));
	check("the next one isn't blocked, and says what is missing",
	      ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_NO_CRT);
	check("with both files away", unlink(key) == 0);
	check("the next one makes the pair", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_OK);

	folder_new("busy");
	m->betweenMs = 60000;
	pid = fork();
	if (pid == 0)
		_exit((int)ensure(m, 300, FALSE));
	m->betweenMs = 0;
	for (int x = 0; (x < 500) && (access(key, F_OK) != 0); x++)
		pause_ms(20);
	check("a start that waits has an end", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_BUSY);
	(void)kill(pid, SIGKILL);
	check("the slow one is killed", waitpid(pid, &status, 0) == pid);
	check("and blocks nobody", ensure(m, 300, FALSE) == SHADOW_CERT_PAIR_NO_CRT);
}

int TestShadowCertPair(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	const char* tmp = getenv("TMPDIR");
	(void)snprintf(root, sizeof(root), "%s/TestShadowCertPair.XXXXXX",
	               (tmp && tmp[0]) ? tmp : "/tmp");
	if (!mkdtemp(root))
	{
		(void)fprintf(stderr, "cannot make a temporary folder\n");
		return -1;
	}

	Maker makers[STARTS] = { 0 };
	BOOL ready = TRUE;
	for (int x = 0; x < STARTS; x++)
	{
		makers[x].key = new_key(EVP_PKEY_RSA);
		makers[x].cert = makers[x].key ? new_cert(makers[x].key) : nullptr;
		ready = ready && makers[x].cert;
	}
	check("make the test's pairs", ready);
	if (ready)
	{
		test_first(&makers[0]);
		test_refused(&makers[0], &makers[1]);
		test_own(&makers[0]);
		test_lock(&makers[0]);
		test_together(makers);
	}

	for (int x = 0; x < STARTS; x++)
	{
		X509_free(makers[x].cert);
		EVP_PKEY_free(makers[x].key);
	}
	folder_remove(root);
	if (failures)
		return -1;
	printf("TestShadowCertPair: all checks passed\n");
	return 0;
}
#else
/* no fork(): what needs no second process and no pair of its own */
int TestShadowCertPair(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
	char text[2048] = { 0 };
	SHADOW_CERT_PAIR pair = { .code = SHADOW_CERT_PAIR_OK };
	if (shadow_cert_pair_text("folder", &pair, text, sizeof(text)))
		return -1;
	pair.code = SHADOW_CERT_PAIR_MISMATCH;
	if (!shadow_cert_pair_text("folder", &pair, text, sizeof(text)) ||
	    !strstr(text, "don't belong together"))
		return -1;
	return 0;
}
#endif
