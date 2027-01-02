/*
 * Copyright (C) 2027 Lubos Dolezel
 *
 * Archives whose header or table of contents makes two readers look in different places. Whoever verifies the signature
 * of an archive relies on libxar for the link between the signed checksum, the table of contents and the files: what
 * is opened must either be consistent or be refused. No real signatures are needed for that, so they are just bytes.
 */
#include <CommonCrypto/CommonDigest.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xar/xar.h>
#include <zlib.h>

#define HEADER_SIZE 28
#define SIGNATURE_SIZE 16
#define DIGEST_SIZE CC_SHA1_DIGEST_LENGTH
#define BLOCK 4096 /* how much of the table of contents libxar reads at once */

static const char kGood[] = "what was signed\n", kBad[] = "something else!\n";
static char path[] = "/tmp/xar-signed-toc.XXXXXX";
static int failures;

static void die(const char *what)
{
	perror(what);
	unlink(path);
	exit(2);
}

struct toc
{
	unsigned char packed[3 * BLOCK], digest[DIGEST_SIZE];
	uLongf length;
};

static void hex(const char *data, char *out)
{
	unsigned char digest[DIGEST_SIZE];
	CC_SHA1(data, strlen(data), digest);
	for (int i = 0; i < DIGEST_SIZE; i++)
		sprintf(out + 2 * i, "%02x", digest[i]);
}

/* A table of contents with one file, whose contents are at offset 100 of the heap. With exact, it is stored in just so many bytes. */
static void make_toc(struct toc *toc, const char *checksum, const char *signatures, const char *data, size_t exact)
{
	char xml[2 * BLOCK], sum[2 * DIGEST_SIZE + 1];
	size_t length = 0;

	hex(data, sum);
	do
	{
		const int padding = exact && length ? (int) (exact - toc->length + length - strlen(xml) ) : 0;
		snprintf(xml, sizeof(xml), "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xar><toc>%s%s<file id=\"1\"><data><length>%zu</length>"
				"<offset>100</offset><size>%zu</size><encoding style=\"application/octet-stream\"/>"
				"<extracted-checksum style=\"sha1\">%s</extracted-checksum><archived-checksum style=\"sha1\">%s</archived-checksum>"
				"</data><type>file</type><name>file</name></file>%*s</toc></xar>",
				checksum, signatures, strlen(data), strlen(data), sum, sum, padding, "");
		length = strlen(xml);
		toc->length = sizeof(toc->packed);
		if (compress2(toc->packed, &toc->length, (const Bytef *) xml, length, exact ? 0 : 9) != Z_OK)
			die("compress2");
	}
	while (exact && toc->length != exact);
	CC_SHA1(toc->packed, toc->length, toc->digest);
}

static void put(int fd, off_t offset, const void *data, size_t length)
{
	if (pwrite(fd, data, length, offset) != (ssize_t) length)
		die("pwrite");
}

static int create(void)
{
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd == -1)
		die(path);
	return fd;
}

static void put_header(int fd, unsigned size, uint64_t toc_length)
{
	unsigned char header[HEADER_SIZE] = { 'x', 'a', 'r', '!', size >> 8, size, 0, 1 };
	for (int i = 0; i < 8; i++)
		header[8 + i] = toc_length >> (56 - 8 * i);
	header[22] = 32; /* nobody checks the uncompressed length */
	header[27] = XAR_CKSUM_SHA1;
	put(fd, 0, header, sizeof(header));
}

static void put_heap(int fd, off_t start, const unsigned char *digest, const char *data)
{
	static const char signature[SIGNATURE_SIZE + 1] = "signature bytes.";
	put(fd, start, digest, DIGEST_SIZE);
	put(fd, start + DIGEST_SIZE, signature, SIGNATURE_SIZE);
	put(fd, start + 100, data, strlen(data));
}

#define CHECKSUM(offset, size) "<checksum style=\"sha1\"><size>" size "</size><offset>" offset "</offset></checksum>"
#define SIGNATURE(element, style, offset, size) \
	"<" element " style=\"" style "\"><offset>" offset "</offset><size>" size "</size></" element ">"
#define ONE_SIGNATURE SIGNATURE("signature", "RSA", "20", "16")

static void result(const char *name, int good)
{
	printf("%s %s\n", good ? "ok  " : "FAIL", name);
	failures += !good;
}

static void expect_refused(const char *name)
{
	xar_t x = xar_open(path, READ);
	result(name, !x);
	if (x)
		xar_close(x);
}

/* The archive opens, every signature is over the checksum of the table of contents, and the file is the right one */
static void expect_consistent(const char *name, const struct toc *toc, const char *data, const char *styles)
{
	xar_t x = xar_open(path, READ);
	char found[64] = "", *contents = NULL;
	size_t length = 0;
	int good = 1;

	if (!x)
	{
		result(name, 0);
		return;
	}
	void *computed = xar_get_toc_checksum(x, &length);
	good = computed && length == DIGEST_SIZE && memcmp(computed, toc->digest, length) == 0;
	free(computed);
	for (xar_signature_t s = xar_signature_first(x); s; s = xar_signature_next(s))
	{
		uint8_t *digest = NULL, *signature = NULL;
		uint32_t digest_length = 0, signature_length = 0;
		good = good && xar_signature_copy_signed_data(s, &digest, &digest_length, &signature, &signature_length, NULL) == 0
				&& digest_length == DIGEST_SIZE && memcmp(digest, toc->digest, DIGEST_SIZE) == 0
				&& signature_length == SIGNATURE_SIZE && memcmp(signature, "signature bytes.", SIGNATURE_SIZE) == 0;
		strlcat(found, xar_signature_type(s), sizeof(found));
		strlcat(found, " ", sizeof(found));
		free(digest);
		free(signature);
	}
	good = good && strcmp(found, styles) == 0;

	xar_iter_t i = xar_iter_new();
	xar_file_t f = xar_file_first(x, i);
	length = 0;
	good = good && f && xar_verify(x, f) == 0 && xar_extract_tobuffersz(x, f, &contents, &length) == 0
			&& length == strlen(data) && memcmp(contents, data, length) == 0;
	free(contents);
	xar_iter_free(i);
	xar_close(x);
	result(name, good);
}

static void write_archive(const struct toc *toc, unsigned header_size, uint64_t toc_length, const char *data)
{
	int fd = create();
	put_header(fd, header_size, toc_length);
	put(fd, header_size, toc->packed, toc->length);
	put_heap(fd, header_size + toc_length, toc->digest, data);
	close(fd);
}

static void refuse_toc(const char *name, const char *checksum, const char *signatures)
{
	struct toc toc;
	make_toc(&toc, checksum, signatures, kGood, 0);
	write_archive(&toc, HEADER_SIZE, toc.length, kGood);
	expect_refused(name);
}

int main(void)
{
	struct toc toc, other;
	int fd = mkstemp(path);

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (fd == -1)
		die(path);
	close(fd);

	make_toc(&toc, CHECKSUM("0", "20"), ONE_SIGNATURE, kGood, 0);
	write_archive(&toc, HEADER_SIZE, toc.length, kGood);
	expect_consistent("an ordinary archive", &toc, kGood, "RSA ");

	/* The checksum is what the file has now, as on macOS 10.14.4 and 27.3; the comment in xar.h says what to compare it with */
	xar_t x = xar_open(path, READ);
	size_t length = 0;
	uint32_t size = 0;
	uint8_t *now = NULL;
	make_toc(&other, CHECKSUM("0", "20"), ONE_SIGNATURE, kBad, 0);
	fd = open(path, O_RDWR);
	put(fd, HEADER_SIZE + toc.length, other.digest, DIGEST_SIZE);
	close(fd);
	void *then = x ? xar_get_toc_checksum(x, &length) : NULL;
	result("a checksum changed after opening", then && length == DIGEST_SIZE && memcmp(then, toc.digest, length) == 0
			&& xar_signature_copy_signed_data(xar_signature_first(x), &now, &size, NULL, NULL, NULL) == 0
			&& size == DIGEST_SIZE && memcmp(now, other.digest, size) == 0);
	free(then);
	free(now);
	if (x)
		xar_close(x);
	expect_refused("... and opened again");

	/* The signed checksum is at 0, where the lower 32 bits of the offset point. 10.14.4 hands that one out, 26.7.3 and
	   27.3 the one of this table of contents. (A sparse file.) */
	make_toc(&other, CHECKSUM("4294967296", "20"), ONE_SIGNATURE, kBad, 0);
	write_archive(&other, HEADER_SIZE, other.length, kBad);
	fd = open(path, O_RDWR);
	put(fd, HEADER_SIZE + other.length, toc.digest, DIGEST_SIZE);
	put(fd, HEADER_SIZE + other.length + (1LL << 32), other.digest, DIGEST_SIZE);
	close(fd);
	expect_consistent("a checksum 4 GB away", &other, kBad, "RSA ");

	make_toc(&other, CHECKSUM("0", "20"), SIGNATURE("signature", "RSA", "4294967316", "16"), kGood, 0);
	write_archive(&other, HEADER_SIZE, other.length, kGood);
	fd = open(path, O_RDWR);
	put(fd, HEADER_SIZE + other.length + (1LL << 32) + 20, "signature bytes.", SIGNATURE_SIZE);
	close(fd);
	expect_consistent("a signature 4 GB away", &other, kGood, "RSA ");

	/* The table of contents follows the header, whose size is in the header, and the heap follows the table of contents.
	   macOS counts with 28 bytes for the heap whatever the header says: it refuses the first and takes the second. */
	write_archive(&toc, 32, toc.length, kGood);
	expect_consistent("a longer header", &toc, kGood, "RSA ");
	write_archive(&toc, 2048, toc.length, kBad);
	fd = open(path, O_RDWR);
	put_heap(fd, HEADER_SIZE + toc.length, toc.digest, kGood);
	put(fd, 2048 + toc.length, other.digest, DIGEST_SIZE);
	close(fd);
	expect_refused("a second heap where the heap of a short header would be");
	fd = open(path, O_RDWR);
	put(fd, 2048 + toc.length, toc.digest, DIGEST_SIZE);
	close(fd);
	x = xar_open(path, READ);
	xar_iter_t i = xar_iter_new();
	result("... with the checksum in both: the file is not the one of the table of contents",
			x && xar_verify(x, xar_file_first(x, i)) != 0);
	xar_iter_free(i);
	if (x)
		xar_close(x);
	write_archive(&toc, HEADER_SIZE, toc.length, kGood);
	fd = open(path, O_RDWR);
	put_header(fd, 20, toc.length);
	close(fd);
	expect_refused("a header that is too short");

	/* The XML ends with the first block that is read, the table of contents does not */
	make_toc(&other, CHECKSUM("0", "20"), ONE_SIGNATURE, kGood, BLOCK);
	write_archive(&other, HEADER_SIZE, BLOCK, kGood);
	expect_consistent("a table of contents of one block", &other, kGood, "RSA ");
	write_archive(&other, HEADER_SIZE, 2 * BLOCK, kBad);
	fd = open(path, O_RDWR);
	put_heap(fd, HEADER_SIZE + BLOCK, other.digest, kGood);
	close(fd);
	expect_refused("another block that the checksum does not cover");
	memset(other.packed + BLOCK, 'x', BLOCK);
	other.length = 2 * BLOCK;
	CC_SHA1(other.packed, other.length, other.digest);
	write_archive(&other, HEADER_SIZE, 2 * BLOCK, kGood);
	expect_consistent("another block that it covers", &other, kGood, "RSA ");
	fd = create();
	put_header(fd, HEADER_SIZE, 2 * BLOCK);
	put(fd, HEADER_SIZE, other.packed, BLOCK + 10);
	close(fd);
	expect_refused("a file that ends in its table of contents");

	/* macOS 10.14.4 to 27.3 only list the first and the last one */
	make_toc(&other, CHECKSUM("0", "20"), ONE_SIGNATURE SIGNATURE("x-signature", "CMS", "20", "16")
			SIGNATURE("signature", "third", "20", "16"), kGood, 0);
	write_archive(&other, HEADER_SIZE, other.length, kGood);
	expect_consistent("three signatures", &other, kGood, "RSA CMS third ");

	refuse_toc("no offset of the checksum", "<checksum style=\"sha1\"><size>20</size></checksum>", ONE_SIGNATURE);
	refuse_toc("an empty offset", CHECKSUM("", "20"), ONE_SIGNATURE);
	refuse_toc("an offset that is no number", CHECKSUM("zero", "20"), ONE_SIGNATURE);
	refuse_toc("a negative offset", CHECKSUM("-18446744073709551616", "20"), ONE_SIGNATURE);
	refuse_toc("an offset of more than 64 bits", CHECKSUM("18446744073709551616", "20"), ONE_SIGNATURE);
	refuse_toc("two offsets, the last one wrong", "<checksum style=\"sha1\"><size>20</size><offset>0</offset><offset>40</offset></checksum>",
			ONE_SIGNATURE);
	refuse_toc("a size of more than 32 bits", CHECKSUM("0", "4294967316"), ONE_SIGNATURE);
	refuse_toc("a wrong size", CHECKSUM("0", "21"), ONE_SIGNATURE);
	refuse_toc("a negative size", CHECKSUM("0", "-18446744073709551596"), ONE_SIGNATURE);
	refuse_toc("a size with something behind it", CHECKSUM("0", "20x"), ONE_SIGNATURE);
	/* macOS 27.3 aborts the program for these two */
	refuse_toc("a negative signature size", CHECKSUM("0", "20"), SIGNATURE("signature", "RSA", "20", "-5"));
	refuse_toc("a signature size of more than 32 bits", CHECKSUM("0", "20"), SIGNATURE("signature", "RSA", "20", "4294967312"));
	refuse_toc("a negative signature offset", CHECKSUM("0", "20"), SIGNATURE("signature", "RSA", "-20", "16"));

	unlink(path);
	puts(failures ? "FAILED" : "PASS");
	return failures != 0;
}
