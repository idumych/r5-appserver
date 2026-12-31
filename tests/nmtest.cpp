// SPDX-License-Identifier: MIT
// Node monitor / live query test for R5 libbe on Renku: reads its own port
// like R5's BLooper does and unflattens with R5's BMessage.
// Usage: nmtest [dir [mount-command unmount-command]]
#include <OS.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <fs_attr.h>

// R5 libbe's BMessage, declared by hand (R5's object is 0x48 bytes).
class BMessage {
public:
	BMessage(unsigned long what);
	~BMessage();
	long Unflatten(const char*);
	void PrintToStream() const;
	char pad[0x80];
};

extern "C" {
long _kstart_watching_vnode_(long dev, long long ino, unsigned long flags, long port, long token);
long _kstop_watching_vnode_(long dev, long long ino, long port, long token);
long _kstop_notifying_(long port, long token);
int _kopen_query_(long dev, const char* q, unsigned long flags, long port, long token, int coe);
long _kclose_query_(int fd);
}

static port_id sPort;

static int
drain(const char* what)
{
	int n = 0;
	char buf[4096];
	int32 code;
	ssize_t size;
	printf("--- after %s\n", what);
	while ((size = read_port_etc(sPort, &code, buf, sizeof(buf), B_RELATIVE_TIMEOUT, 500000)) >= 0) {
		int32 token = *(int32*)(buf + 17);
		printf("flags %02x\n", (unsigned char)buf[16]);
		printf("code %.4s size %ld hdrsize %ld token %ld\n", (char*)&code, (long)size,
			(long)*(int32*)(buf + 8), (long)token);
		printf("magic %08lx (R5: 464f4231 'FOB1')\n", (unsigned long)*(uint32*)buf);
		BMessage m(0);
		long st = m.Unflatten(buf);
		if (st != 0) printf("Unflatten: %lx\n", st);
		else m.PrintToStream();
		n++;
	}
	fflush(stdout);
	return n;
}

int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/boot/home/nmtest.dir";
	char path[512], path2[512];
	struct stat st;
	sPort = create_port(50, "nmtest");
	mkdir(dir, 0755);
	if (stat(dir, &st) != 0) { perror("stat"); return 1; }
	printf("dir dev %ld ino %lld\n", (long)st.st_dev, (long long)st.st_ino);

	long r = _kstart_watching_vnode_(st.st_dev, st.st_ino, 0x0f /*B_WATCH_ALL*/, sPort, 7);
	printf("watch dir: %lx\n", r);
	r = _kstart_watching_vnode_(-1, -1, 0, sPort, -2);
	printf("watch mounts: %lx\n", r);
	int q = _kopen_query_(st.st_dev, "name==nmtest_q*", 1, sPort, 9, 1);
	printf("query fd %d\n", q);

	snprintf(path, sizeof(path), "%s/nmtest_q1", dir);
	int fd = open(path, O_CREAT | O_WRONLY, 0644);
	close(fd);
	drain("create");
	snprintf(path2, sizeof(path2), "%s/nmtest_q2", dir);
	rename(path, path2);
	drain("rename");
	{
		struct stat fst;
		int f = open(path2, O_WRONLY);
		fstat(f, &fst);
		printf("watch file: %lx\n", _kstart_watching_vnode_(fst.st_dev, fst.st_ino, 0x06 /*STAT|ATTR*/, sPort, 11));
		write(f, "hello", 5);
		fs_write_attr(f, "nmtest:attr", 'CSTR', 0, "x", 2);
		close(f);
		drain("write + attr");
		_kstop_notifying_(sPort, 11);
	}
	unlink(path2);
	drain("remove");
	if (argc > 2) {
		system(argv[2]);
		drain("mount");
		system(argv[3]);
		drain("unmount");
	}

	r = _kstop_watching_vnode_(st.st_dev, st.st_ino, sPort, 7);
	printf("stop watching: %lx\n", r);
	_kclose_query_(q);
	fd = open(path, O_CREAT | O_WRONLY, 0644);
	close(fd);
	unlink(path);
	printf("after stop: %d messages (want 0)\n", drain("stop"));
	r = _kstop_notifying_(sPort, -2);
	printf("stop notifying: %lx\n", r);
	rmdir(dir);
	return 0;
}
