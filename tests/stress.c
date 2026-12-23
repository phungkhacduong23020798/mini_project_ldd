#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { WORKERS = 4, LIMIT = 2000000 };
struct record { uint32_t writer, seq; unsigned char payload[56]; };
_Static_assert(sizeof(struct record) == 64, "atomic record size");
static unsigned char seen[WORKERS][LIMIT];
static uint32_t sent[WORKERS];
static pthread_mutex_t tally = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t start;
static struct timespec until;

static void check(int ok, const char *msg)
{
	if (!ok) {
		fprintf(stderr, "FAIL %s\n", msg);
		exit(1);
	}
}

static struct record record_for(unsigned id, unsigned seq)
{
	struct record r = { .writer = id, .seq = seq };
	for (size_t i = 0; i < sizeof(r.payload); i++)
		r.payload[i] = (id * 37 + seq * 17 + (seq >> 8) + i) & 255;
	return r;
}

static void *writer(void *arg)
{
	unsigned id = *(unsigned *)arg;
	int fd = open("/dev/sbpipe0", O_WRONLY);
	check(fd >= 0, "open writer");
	pthread_barrier_wait(&start);
	for (unsigned seq = 0; ; seq++) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec > until.tv_sec ||
		    (now.tv_sec == until.tv_sec && now.tv_nsec >= until.tv_nsec))
			break;
		check(seq < LIMIT, "sequence limit");
		struct record r = record_for(id, seq);
		check(write(fd, &r, sizeof(r)) == sizeof(r), "atomic write");
		sent[id]++;
		if (!(seq % 16))
			usleep(1000);
	}
	close(fd);
	return NULL;
}

static void *reader(void *arg)
{
	(void)arg;
	struct record r;
	int fd = open("/dev/sbpipe0", O_RDONLY);
	check(fd >= 0, "open reader");
	pthread_barrier_wait(&start);
	ssize_t n;
	while ((n = read(fd, &r, sizeof(r))) != 0) {
		check(n == sizeof(r) && r.writer < WORKERS && r.seq < LIMIT, "framing");
		struct record expected = record_for(r.writer, r.seq);
		check(!memcmp(&r, &expected, sizeof(r)), "payload");
		pthread_mutex_lock(&tally);
		check(!seen[r.writer][r.seq], "duplicate");
		seen[r.writer][r.seq] = 1;
		pthread_mutex_unlock(&tally);
	}
	close(fd);
	return NULL;
}

int main(void)
{
	unsigned ids[WORKERS];
	pthread_t producers[WORKERS], consumers[WORKERS];
	int hold = open("/dev/sbpipe0", O_WRONLY);
	check(hold >= 0, "hold writer open");
	check(!pthread_barrier_init(&start, NULL, 2 * WORKERS + 1), "barrier");
	for (unsigned i = 0; i < WORKERS; i++) {
		ids[i] = i;
		check(!pthread_create(&consumers[i], NULL, reader, NULL), "reader thread");
		check(!pthread_create(&producers[i], NULL, writer, &ids[i]), "writer thread");
	}
	clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_sec += 61;
	pthread_barrier_wait(&start);
	for (unsigned i = 0; i < WORKERS; i++)
		pthread_join(producers[i], NULL);
	close(hold);
	for (unsigned i = 0; i < WORKERS; i++)
		pthread_join(consumers[i], NULL);
	for (unsigned i = 0; i < WORKERS; i++) {
		check(sent[i] > 0, "writer made progress");
		for (unsigned seq = 0; seq < LIMIT; seq++)
			check(seen[i][seq] == (seq < sent[i]), "missing or unexpected record");
		printf("writer %u: %u records verified\n", i, sent[i]);
	}
	puts("PASS 4 writers + 4 readers, atomicity and exact delivery");
	return 0;
}
