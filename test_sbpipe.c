// SPDX-License-Identifier: GPL-2.0
/* Bo test cho sbpipe. Cach dung: ./test_sbpipe [so_giay_stress] */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"
#define CHECK(c) do { if (!(c)) { \
	printf("  loi o dong %d: %s (errno=%d)\n", __LINE__, #c, errno); \
	fflush(stdout); _exit(1); } } while (0)

static size_t cap = 4096;
static int stress_secs = 60;

static void msleep(int ms) { usleep(ms * 1000); }

static int xopen(const char *path, int flags)
{
	int fd = open(path, flags);

	CHECK(fd >= 0);
	return fd;
}

/* doc het du lieu con lai tu test truoc */
static void drain(const char *path)
{
	char b[512];
	int fd = xopen(path, O_RDONLY | O_NONBLOCK);
	int i;

	for (i = 0; i < 100000 && read(fd, b, sizeof(b)) > 0; i++)
		;
	close(fd);
}

static void fill(int fd, size_t n)
{
	char b[256];

	memset(b, 'f', sizeof(b));
	while (n) {
		ssize_t r = write(fd, b, n < sizeof(b) ? n : sizeof(b));

		CHECK(r > 0);
		n -= r;
	}
}

/* mot loi goi read/write chay trong thread rieng */
struct job {
	int fd, is_write, err;
	char buf[64];
	size_t len;
	ssize_t ret;
	atomic_int done;
	pthread_t th;
};

static void *job_fn(void *p)
{
	struct job *j = p;

	j->ret = j->is_write ? write(j->fd, j->buf, j->len)
			     : read(j->fd, j->buf, j->len);
	j->err = errno;
	atomic_store(&j->done, 1);
	return NULL;
}

static void start(struct job *j, int fd, int is_write, size_t len)
{
	memset(j, 0, sizeof(*j));
	memset(j->buf, 'j', sizeof(j->buf));
	j->fd = fd;
	j->is_write = is_write;
	j->len = len;
	CHECK(pthread_create(&j->th, NULL, job_fn, j) == 0);
	msleep(500);
}

static void tc01(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	char b[16];

	CHECK(write(w, "0123456789", 10) == 10);
	CHECK(read(r, b, 4) == 4 && !memcmp(b, "0123", 4));
	CHECK(read(r, b, 10) == 6 && !memcmp(b, "456789", 6));
}

static void tc02(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	struct job j;

	start(&j, r, 0, 8);
	CHECK(!atomic_load(&j.done));
	CHECK(write(w, "abc", 3) == 3);
	pthread_join(j.th, NULL);
	CHECK(j.ret == 3 && !memcmp(j.buf, "abc", 3));
}

static void tc03(void)
{
	int r = xopen(DEV0, O_RDONLY), w;
	struct job j;
	char b[8];

	CHECK(read(r, b, sizeof(b)) == 0);
	/* reader dang ngu phai nhan EOF khi writer cuoi dong */
	w = xopen(DEV0, O_WRONLY);
	start(&j, r, 0, 8);
	CHECK(!atomic_load(&j.done));
	close(w);
	pthread_join(j.th, NULL);
	CHECK(j.ret == 0);
}

static void tc04(void)
{
	int w = xopen(DEV0, O_WRONLY);
	char b[200] = { 0 };

	fill(w, cap - 100);
	CHECK(write(w, b, sizeof(b)) == 100);
}

static void tc05(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	struct job j;
	char b[100];

	fill(w, cap);
	start(&j, w, 1, 10);
	CHECK(!atomic_load(&j.done));
	CHECK(read(r, b, sizeof(b)) == 100);
	pthread_join(j.th, NULL);
	CHECK(j.ret == 10);
}

#define T6_WRITERS 4
#define T6_RECS 500

static void *t6_writer(void *p)
{
	int fd = xopen(DEV0, O_WRONLY), i;
	char rec[64];

	memset(rec, 'A' + (int)(intptr_t)p, sizeof(rec));
	for (i = 0; i < T6_RECS; i++)
		CHECK(write(fd, rec, sizeof(rec)) == sizeof(rec));
	close(fd);
	return NULL;
}

static void tc06(void)
{
	static char all[T6_WRITERS * T6_RECS * 64];
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY), i, k;
	pthread_t th[T6_WRITERS];
	size_t got = 0;
	char b[64] = { 0 };

	/* con 10 byte trong: write 64 khong duoc ghi mot phan */
	fill(w, cap - 10);
	CHECK(fcntl(w, F_SETFL, O_NONBLOCK) == 0);
	CHECK(write(w, b, 64) == -1 && errno == EAGAIN);
	drain(DEV0);	/* w van mo nen drain dung khi gap EAGAIN */

	for (i = 0; i < T6_WRITERS; i++)
		CHECK(!pthread_create(&th[i], NULL, t6_writer,
				      (void *)(intptr_t)i));
	while (got < sizeof(all)) {
		size_t want = sizeof(all) - got;
		ssize_t n = read(r, all + got, want < 37 ? want : 37);

		CHECK(n > 0);
		got += n;
	}
	for (i = 0; i < T6_WRITERS; i++)
		pthread_join(th[i], NULL);
	for (i = 0; i < T6_WRITERS * T6_RECS; i++)
		for (k = 1; k < 64; k++)
			CHECK(all[i * 64 + k] == all[i * 64]);
}

static void tc07(void)
{
	int w = xopen(DEV0, O_WRONLY | O_NONBLOCK);
	int r = xopen(DEV0, O_RDONLY | O_NONBLOCK);
	char b[8] = { 0 };

	CHECK(read(r, b, sizeof(b)) == -1 && errno == EAGAIN);
	fill(w, cap);
	CHECK(write(w, b, sizeof(b)) == -1 && errno == EAGAIN);
}

static void on_sig(int s) { (void)s; }

static void interrupt_job(struct job *j)
{
	int i;

	CHECK(!atomic_load(&j->done));
	for (i = 0; i < 20 && !atomic_load(&j->done); i++) {
		pthread_kill(j->th, SIGUSR1);
		msleep(100);
	}
	CHECK(atomic_load(&j->done));
	pthread_join(j->th, NULL);
	CHECK(j->ret == -1 && j->err == EINTR);
}

static void tc08(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	struct sigaction sa;
	struct job j;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;		/* khong dat SA_RESTART */
	CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);

	start(&j, r, 0, 8);
	interrupt_job(&j);
	fill(w, cap);
	start(&j, w, 1, 8);
	interrupt_job(&j);
}

static void tc09(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	void *bad = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS,
			 -1, 0);
	char b[16];

	CHECK(bad != MAP_FAILED);
	CHECK(write(w, "abc", 3) == 3);
	CHECK(read(r, bad, 3) == -1 && errno == EFAULT);
	CHECK(write(w, bad, 10) == -1 && errno == EFAULT);
	CHECK(read(r, b, sizeof(b)) == 3 && !memcmp(b, "abc", 3));
}

static short revents(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT };

	CHECK(poll(&p, 1, 0) >= 0);
	return p.revents & (POLLIN | POLLOUT);
}

static void *late_write(void *p)
{
	msleep(500);
	CHECK(write(*(int *)p, "x", 1) == 1);
	return NULL;
}

static void tc10(void)
{
	int w = xopen(DEV0, O_WRONLY), r = xopen(DEV0, O_RDONLY);
	struct pollfd p = { .fd = r, .events = POLLIN };
	pthread_t th;

	CHECK(revents(r) == POLLOUT);
	/* poll dang ngu phai duoc danh thuc khi co du lieu */
	CHECK(!pthread_create(&th, NULL, late_write, &w));
	CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN));
	pthread_join(th, NULL);
	CHECK(revents(r) == (POLLIN | POLLOUT));
	fill(w, cap - 1);
	CHECK(revents(r) == POLLIN);
}

static void tc12(void)
{
	int r = xopen(DEV0, O_RDONLY);

	CHECK(lseek(r, 0, SEEK_SET) == -1 && errno == ESPIPE);
}

static void tc13(void)
{
	int w0 = xopen(DEV0, O_WRONLY), w1 = xopen(DEV1, O_WRONLY);
	int r1 = xopen(DEV1, O_RDONLY | O_NONBLOCK);
	char b[8];

	CHECK(w1 >= 0);
	CHECK(write(w0, "zz", 2) == 2);
	CHECK(read(r1, b, sizeof(b)) == -1 && errno == EAGAIN);
}

/* ---- TC14: stress 4 writer, 4 reader ---- */
#define NW 4
#define NR 4
#define MAXSEQ (1u << 24)

struct rec {		/* 32 byte, ghi nguyen khoi vi <= 64 */
	uint32_t magic, writer, seq, check;
	unsigned char pad[16];
};

static atomic_uchar *seen[NW];
static uint32_t sent[NW];
static int wfd[NW];
static time_t deadline;

static time_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

static void make_rec(struct rec *x, uint32_t w, uint32_t seq)
{
	x->magic = 0x53425049;
	x->writer = w;
	x->seq = seq;
	x->check = ~(w * 2654435761u + seq);
	memset(x->pad, (int)((w * 64 + seq) & 0xff), sizeof(x->pad));
}

static void *st_writer(void *p)
{
	uint32_t id = (uint32_t)(intptr_t)p, seq;
	struct rec x;

	for (seq = 0; seq < MAXSEQ && now() < deadline; seq++) {
		make_rec(&x, id, seq);
		CHECK(write(wfd[id], &x, sizeof(x)) == sizeof(x));
	}
	sent[id] = seq;
	close(wfd[id]);
	return NULL;
}

static void *st_reader(void *p)
{
	int fd = xopen(DEV0, O_RDONLY);
	unsigned int turn = (unsigned int)(intptr_t)p;
	struct rec x[4], want;
	ssize_t n;
	int i;

	/* reader da mo truoc khi writer nao kip dong */
	while ((n = read(fd, x, (turn++ % 4 + 1) * sizeof(x[0]))) > 0) {
		CHECK(n % sizeof(x[0]) == 0);
		for (i = 0; i < (int)(n / sizeof(x[0])); i++) {
			unsigned char bit, old;

			CHECK(x[i].writer < NW && x[i].seq < MAXSEQ);
			make_rec(&want, x[i].writer, x[i].seq);
			CHECK(!memcmp(&x[i], &want, sizeof(want)));
			bit = 1u << (x[i].seq % 8);
			old = atomic_fetch_or(&seen[x[i].writer][x[i].seq / 8],
					      bit);
			CHECK(!(old & bit));		/* doc hai lan */
		}
	}
	CHECK(n == 0);
	close(fd);
	return NULL;
}

static void tc14(void)
{
	pthread_t wt[NW], rt[NR];
	unsigned long long total = 0;
	uint32_t s;
	int i;

	for (i = 0; i < NW; i++) {
		seen[i] = calloc(MAXSEQ / 8, 1);
		CHECK(seen[i]);
		wfd[i] = xopen(DEV0, O_WRONLY);
	}
	deadline = now() + stress_secs;
	for (i = 0; i < NR; i++)
		CHECK(!pthread_create(&rt[i], NULL, st_reader,
				      (void *)(intptr_t)i));
	for (i = 0; i < NW; i++)
		CHECK(!pthread_create(&wt[i], NULL, st_writer,
				      (void *)(intptr_t)i));
	for (i = 0; i < NW; i++)
		pthread_join(wt[i], NULL);
	for (i = 0; i < NR; i++)
		pthread_join(rt[i], NULL);
	for (i = 0; i < NW; i++) {
		for (s = 0; s < sent[i]; s++)	/* khong mat ban ghi nao */
			CHECK(seen[i][s / 8] & (1u << (s % 8)));
		total += sent[i];
	}
	printf("  %llu ban ghi, %d giay\n", total, stress_secs);
	fflush(stdout);
}

/* chay moi test trong tien trinh rieng, treo qua lau tinh la FAIL */
static int run(const char *name, void (*fn)(void), int timeout)
{
	int status = 0, i, ok = 0;
	pid_t pid;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		drain(DEV0);
		drain(DEV1);
		fn();
		_exit(0);
	}
	for (i = 0; pid > 0 && i < timeout * 10; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid) {
			ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
			break;
		}
		msleep(100);
	}
	if (pid > 0 && i == timeout * 10) {
		printf("  qua thoi gian %d giay\n", timeout);
		kill(-pid, SIGKILL);
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}
	printf("%s %s\n", name, ok ? "PASS" : "FAIL");
	return !ok;
}

int main(int argc, char **argv)
{
	FILE *f = fopen("/sys/module/sbpipe/parameters/capacity", "r");
	int fail = 0;

	if (f) {
		if (fscanf(f, "%zu", &cap) != 1)
			cap = 4096;
		fclose(f);
	}
	if (argc > 1)
		stress_secs = atoi(argv[1]);

	fail += run("TC01", tc01, 20);
	fail += run("TC02", tc02, 20);
	fail += run("TC03", tc03, 20);
	fail += run("TC04", tc04, 20);
	fail += run("TC05", tc05, 20);
	fail += run("TC06", tc06, 120);
	fail += run("TC07", tc07, 20);
	fail += run("TC08", tc08, 20);
	fail += run("TC09", tc09, 20);
	fail += run("TC10", tc10, 20);
	fail += run("TC12", tc12, 20);
	fail += run("TC13", tc13, 20);
	fail += run("TC14", tc14, stress_secs + 180);
	printf("So test FAIL: %d\n", fail);
	return fail != 0;
}
