/*
 * Copyright (C) 2027 Lubos Dolezel
 *
 * Extracts members whose names or order are unusual: each has to be written below the current directory with its contents,
 * however few of the other members are extracted with it.
 */
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xar/xar.h>
#include <zlib.h>

#define HEADER_SIZE 28
#define DATA "<data><offset>20</offset><size>5</size><length>5</length><encoding style=\"application/octet-stream\"/></data>"

static char top[] = "/tmp/xar-members.XXXXXX";
static int failures;

static void result(const char *name, int good)
{
	printf("%s %s\n", good ? "ok  " : "FAIL", name);
	failures += !good;
}

static void die(const char *what)
{
	perror(what);
	exit(2);
}

/* Writes an archive with these members, and goes to a new directory to extract it in. */
static xar_t open_archive(const char *name, const char *members)
{
	char xml[4096];
	unsigned char archive[8192] = { 'x', 'a', 'r', '!', 0, HEADER_SIZE, 0, 1 };
	uLongf length = 4096;
	snprintf(xml, sizeof(xml), "<?xml version=\"1.0\" encoding=\"UTF-8\"?><xar><toc><checksum style=\"sha1\"><offset>0</offset>"
			"<size>20</size></checksum>%s</toc></xar>", members);
	if (compress(archive + HEADER_SIZE, &length, (const Bytef *) xml, strlen(xml)) != Z_OK)
		die("compress");
	archive[14] = length >> 8;
	archive[15] = length;
	archive[22] = strlen(xml) >> 8;
	archive[23] = strlen(xml);
	archive[27] = XAR_CKSUM_SHA1;
	CC_SHA1(archive + HEADER_SIZE, length, archive + HEADER_SIZE + length);
	memcpy(archive + HEADER_SIZE + length + 20, "hello", 5);

	if (chdir(top) != 0 || mkdir(name, 0700) != 0 || chdir(name) != 0)
		die(name);
	int fd = open("../archive.xar", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (write(fd, archive, HEADER_SIZE + length + 25) < 0 || close(fd) != 0)
		die("archive.xar");
	xar_t x = xar_open("../archive.xar", READ);
	if (!x)
		die("xar_open");
	return x;
}

/* Extracts the members with this id, or all, and returns whether each succeeded. */
static int extract(xar_t x, const char *id)
{
	int good = 1;
	xar_iter_t i = xar_iter_new();
	for (xar_file_t f = xar_file_first(x, i); f; f = xar_file_next(i))
		if (!id || strcmp(xar_attr_get(f, NULL, "id"), id) == 0)
			good = xar_extract(x, f) == 0 && good;
	xar_iter_free(i);
	xar_close(x);
	return good;
}

static int says_hello(const char *path)
{
	char text[16] = "";
	struct stat sb;
	int fd = open(path, O_RDONLY | O_NOFOLLOW);
	int good = fd >= 0 && fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode) && read(fd, text, sizeof(text)) == 5 && strcmp(text, "hello") == 0;
	if (fd >= 0)
		close(fd);
	return good;
}

static int same_file(const char *a, const char *b)
{
	struct stat sa, sb;
	return lstat(a, &sa) == 0 && lstat(b, &sb) == 0 && sa.st_ino == sb.st_ino && sa.st_dev == sb.st_dev;
}

int main(void)
{
	/* the library goes through the top of an archive from the last member to the first */
	static const char links[] = "<file id=\"2\"><name>b</name><type link=\"1\">hardlink</type></file>"
			"<file id=\"1\"><name>a</name><type link=\"original\">hardlink</type>" DATA "</file>";
	int good;
	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(30); /* one of them used to search forever */
	if (!mkdtemp(top))
		die(top);

	good = extract(open_archive("links", links), NULL);
	result("a hard link and its original are one file", good && says_hello("b") && same_file("a", "b"));

	good = extract(open_archive("copy", links), "2");
	result("a hard link without its original", good && says_hello("b") && access("a", F_OK) != 0);

	xar_t x = open_archive("symlink", links);
	FILE *outside = fopen("../outside", "w");
	if (!outside || fclose(outside) != 0 || chmod("../outside", 0600) != 0 || symlink("../outside", "a") != 0)
		die("outside");
	good = extract(x, "2");
	result("a hard link, with a symlink in the place of its original", good && says_hello("b") && !same_file("b", "../outside"));

	good = extract(open_archive("slash", "<file id=\"3\"><name>d</name><type link=\"2\">hardlink</type></file>"
			"<file id=\"1\"><name>x/y</name><type>directory</type><mode>0755</mode>"
			"<file id=\"2\"><name>c</name><type link=\"original\">hardlink</type>" DATA "</file></file>"), NULL);
	result("a file in a directory with / in its name", says_hello("x:y/c"));
	result("a hard link to it", good && same_file("x:y/c", "d"));

	extract(open_archive("nameless", "<file id=\"2\"><name>dir</name><type>directory</type><mode>0755</mode>"
			"<file id=\"3\"><name>c</name><type>file</type>" DATA "</file></file><file id=\"1\"><type>file</type>" DATA "</file>"), "3");
	result("a file in a directory, after one without a name", says_hello("dir/c"));

	good = extract(open_archive("nameless-dir", "<file id=\"1\"><type>directory</type><file id=\"2\"><name>c</name><type>file</type>" DATA
			"</file></file>"), NULL);
	result("a directory without a name is refused", !good && access("c", F_OK) != 0);

	if (chdir("/") == 0)
	{
		char command[64];
		snprintf(command, sizeof(command), "/bin/rm -r %s", top);
		system(command);
	}
	puts(failures ? "FAILED" : "all passed");
	return failures != 0;
}
