#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #expr, errno); \
	exit(1); } } while (0)

static int ready(int fd, short events)
{
	struct pollfd p = { .fd = fd, .events = events };
	CHECK(poll(&p, 1, 0) >= 0);
	return p.revents;
}

static void noop(int sig) { (void)sig; }

/* A separate child performs the blocking syscall; the parent supplies the event. */
enum scenario { DATA, EOF_LAST, SPACE, INTR_READ, INTR_WRITE, WAIT_READABLE, WAIT_WRITABLE };

static void blocking_case(enum scenario what)
{
	char data[128] = {0}, byte;
	int rd = open("/dev/sbpipe0", O_RDONLY);
	int wr = open("/dev/sbpipe0", O_WRONLY);
	int wr2 = open("/dev/sbpipe0", O_WRONLY);
	int syncfd[2], status;
	int writing = what == SPACE || what == INTR_WRITE || what == WAIT_WRITABLE;

	CHECK(rd >= 0 && wr >= 0 && wr2 >= 0 && pipe(syncfd) == 0);
	if (writing)
		CHECK(write(wr, data, sizeof(data)) == sizeof(data));
	pid_t child = fork();
	CHECK(child >= 0);
	if (!child) {
		struct sigaction sa = { .sa_handler = noop };
		sigemptyset(&sa.sa_mask);
		CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);
		close(wr2);
		if (!writing)
			close(wr);
		close(syncfd[0]);
		CHECK(write(syncfd[1], "r", 1) == 1);
		ssize_t n;
		if (what == WAIT_READABLE || what == WAIT_WRITABLE) {
			struct pollfd p = { .fd = writing ? wr : rd,
					    .events = writing ? POLLOUT : POLLIN };
			CHECK(poll(&p, 1, 5000) == 1 && (p.revents & p.events));
		} else {
			n = writing ? write(wr, data, 64) : read(rd, &byte, 1);
			if (what == INTR_READ || what == INTR_WRITE)
				CHECK(n == -1 && errno == EINTR);
			else if (what == DATA && n == -1 && errno == EAGAIN) {
				fputs("FAIL blocking reader returned EAGAIN after wake\n", stderr);
				_exit(1);
			} else if (what == DATA)
				CHECK(n == 1 && byte == 'x');
			else
				CHECK(n == (writing ? 64 : 0));
		}
		_exit(0);
	}
	close(syncfd[1]);
	CHECK(read(syncfd[0], &byte, 1) == 1);
	close(syncfd[0]);
	close(wr2);
	usleep(50000);
	CHECK(waitpid(child, &status, WNOHANG) == 0);
	switch (what) {
	case EOF_LAST: close(wr); wr = -1; break;
	case DATA: case WAIT_READABLE: CHECK(write(wr, "x", 1) == 1); break;
	case INTR_READ: case INTR_WRITE: CHECK(kill(child, SIGUSR1) == 0); break;
	case SPACE:
		CHECK(read(rd, data, 63) == 63);
		usleep(50000);
		CHECK(waitpid(child, &status, WNOHANG) == 0);
		CHECK(read(rd, data, 1) == 1);
		break;
	case WAIT_WRITABLE: CHECK(read(rd, data, 1) == 1); break;
	}
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	if (wr >= 0)
		close(wr);
	while (read(rd, data, sizeof(data)) > 0) {}
	close(rd);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "default-capacity")) {
		char payload[4097] = {0};
		const char *nodes[] = { "/dev/sbpipe0", "/dev/sbpipe1" };

		for (unsigned i = 0; i < 2; i++) {
			int fd = open(nodes[i], O_RDWR | O_NONBLOCK);
			CHECK(fd >= 0);
			CHECK(write(fd, payload, sizeof(payload)) == 4096);
			CHECK(write(fd, payload, 1) == -1 && errno == EAGAIN);
			CHECK(read(fd, payload, sizeof(payload)) == 4096);
			close(fd);
		}
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "wake-read")) {
		blocking_case(DATA);
		return 0;
	}
	char data[256], out[256];
	int fd = open("/dev/sbpipe0", O_RDWR | O_NONBLOCK);
	int other = open("/dev/sbpipe1", O_RDWR | O_NONBLOCK);
	CHECK(fd >= 0 && other >= 0);
	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (char)i;
	CHECK(lseek(fd, 0, SEEK_SET) == -1 && errno == ESPIPE);
	CHECK(read(fd, out, 1) == -1 && errno == EAGAIN);
	CHECK(read(fd, out, 0) == 0 && write(fd, data, 0) == 0);
	CHECK(ready(fd, POLLIN | POLLOUT) == POLLOUT);
	CHECK(write(fd, data, 96) == 96);
	CHECK(read(fd, out, 80) == 80 && !memcmp(out, data, 80));
	CHECK(write(fd, data + 96, 80) == 80);
	CHECK(read(other, out, 1) == -1 && errno == EAGAIN);
	CHECK(read(fd, out, 128) == 96 && !memcmp(out, data + 80, 96));
	CHECK(write(fd, data, 112) == 112);
	CHECK(write(fd, data + 112, 64) == -1 && errno == EAGAIN);
	CHECK(write(fd, data + 112, 65) == 16);
	CHECK(ready(fd, POLLIN | POLLOUT) == POLLIN);
	CHECK(write(fd, data, 1) == -1 && errno == EAGAIN);
	CHECK(write(other, "B", 1) == 1);
	CHECK(read(fd, out, 128) == 128 && !memcmp(out, data, 128));
	CHECK(read(other, out, 1) == 1 && out[0] == 'B');
	puts("PASS FIFO wrap, isolation, short writes, atomic threshold, poll, ESPIPE, EAGAIN");
	long page = sysconf(_SC_PAGESIZE);
	char *map = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(map != MAP_FAILED && mprotect(map + page, page, PROT_NONE) == 0);
	CHECK(write(fd, data, 16) == 16);
	for (int valid = 0; valid <= 4; valid += 4) {
		CHECK(write(fd, map + page - valid, 8) == -1 && errno == EFAULT);
		CHECK(read(fd, map + page - valid, 8) == -1 && errno == EFAULT);
	}
	CHECK(munmap(map, 2 * page) == 0);
	CHECK(read(fd, out, 128) == 16 && !memcmp(out, data, 16));
	puts("PASS EFAULT preserves queued bytes");
	close(fd);
	close(other);
	for (enum scenario s = DATA; s <= WAIT_WRITABLE; s++) {
		blocking_case(s);
		printf("PASS blocking case %d\n", s);
	}
	int rd = open("/dev/sbpipe0", O_RDONLY | O_NONBLOCK);
	int wr = open("/dev/sbpipe0", O_WRONLY);
	CHECK(rd >= 0 && wr >= 0 && write(wr, "x", 1) == 1);
	close(wr);
	CHECK(read(rd, out, 8) == 1 && out[0] == 'x' && read(rd, out, 8) == 0);
	close(rd);
	puts("PASS drain before EOF");
	return 0;
}
