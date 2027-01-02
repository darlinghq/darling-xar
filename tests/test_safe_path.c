#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "xar.h"
#include "archive.h"
#include "filetree.h"
#include "util.h"

static int failures = 0;

static void check_path_eq(const char *label, xar_file_t f, const char *expected) {
	char *got = xar_get_safe_path(f);
	if (expected == NULL) {
		if (got != NULL) {
			fprintf(stderr, "FAIL [%s]: expected NULL, got \"%s\"\n", label, got);
			failures++;
		}
	} else {
		if (got == NULL || strcmp(got, expected) != 0) {
			fprintf(stderr, "FAIL [%s]: expected \"%s\", got %s\n",
				label, expected, got ? got : "(null)");
			failures++;
		}
	}
	free(got);
}

static xar_file_t make_node(xar_file_t parent, const char *name, const char *fspath) {
	xar_file_t f = calloc(1, sizeof(struct __xar_file_t));
	if (!f) {
		perror("calloc");
		exit(2);
	}
	XAR_FILE(f)->parent = parent;
	if (name != NULL)
		xar_prop_set(f, "name", name);
	if (fspath != NULL)
		XAR_FILE(f)->fspath = strdup(fspath);
	return f;
}

static void test_safe_path_cases(void) {
	xar_file_t plain = make_node(NULL, "hello.txt", "hello.txt");
	check_path_eq("plain", plain, "hello.txt");

	xar_file_t dir = make_node(NULL, "dir", "dir");
	xar_file_t sub = make_node(dir, "sub", "dir/sub");
	xar_file_t nested = make_node(sub, "file.txt", "dir/sub/file.txt");
	check_path_eq("nested", nested, "dir/sub/file.txt");

	xar_file_t slash = make_node(NULL, "a/b", "a/b");
	check_path_eq("embedded-slash", slash, "a:b");

	xar_file_t nested_slash = make_node(dir, "a/b", "dir/a/b");
	check_path_eq("nested-slash", nested_slash, "dir/a:b");

	xar_file_t dot = make_node(NULL, ".", ".");
	check_path_eq("dot", dot, NULL);

	xar_file_t dotdot = make_node(NULL, "..", "..");
	check_path_eq("dotdot", dotdot, NULL);

	xar_file_t dir_dotdot = make_node(dir, "..", "dir/..");
	check_path_eq("child-dotdot", dir_dotdot, NULL);

	xar_file_t dotdot_child = make_node(dotdot, "file.txt", "../file.txt");
	check_path_eq("parent-dotdot", dotdot_child, NULL);

	xar_file_t empty = make_node(NULL, "", "");
	check_path_eq("empty-top", empty, NULL);

	xar_file_t empty_parent_child = make_node(empty, "file.txt", "/file.txt");
	check_path_eq("empty-parent", empty_parent_child, NULL);

	xar_file_t empty_child = make_node(dir, "", "dir/");
	check_path_eq("empty-child", empty_child, NULL);

	xar_file_t missing_name = make_node(NULL, NULL, NULL);
	check_path_eq("null-name", missing_name, NULL);

	xar_file_free(plain);
	xar_file_free(nested);
	xar_file_free(sub);
	xar_file_free(nested_slash);
	xar_file_free(dir_dotdot);
	xar_file_free(empty_child);
	xar_file_free(dir);
	xar_file_free(slash);
	xar_file_free(dot);
	xar_file_free(dotdot_child);
	xar_file_free(dotdot);
	xar_file_free(empty_parent_child);
	xar_file_free(empty);
	xar_file_free(missing_name);
}

struct err_record {
	int count;
	int32_t last_sev;
	int32_t last_err;
	char last_msg[256];
};

static int32_t record_err(int32_t sev, int32_t err, xar_errctx_t ctx, void *usrctx) {
	struct err_record *rec = (struct err_record *)usrctx;
	const char *s = xar_err_get_string(ctx);
	rec->count++;
	rec->last_sev = sev;
	rec->last_err = err;
	if (s) {
		snprintf(rec->last_msg, sizeof(rec->last_msg), "%s", s);
	} else {
		rec->last_msg[0] = '\0';
	}
	return 0;
}

static void test_extract_refused_paths(void) {
	char tmpl[] = "/tmp/xar-safe-path-test-XXXXXX";
	char *tmpdir = mkdtemp(tmpl);
	char orig_cwd[PATH_MAX];
	char archive_path[PATH_MAX];
	struct stat sb;

	if (!tmpdir) {
		perror("mkdtemp");
		exit(2);
	}
	if (!getcwd(orig_cwd, sizeof(orig_cwd))) {
		perror("getcwd");
		exit(2);
	}
	if (chdir(tmpdir) != 0) {
		perror("chdir");
		exit(2);
	}

	snprintf(archive_path, sizeof(archive_path), "%s/sample.xar", tmpdir);

	/* Create a small valid archive containing dir/ and dir/ok.txt. */
	if (mkdir("src_dir", 0755) != 0) {
		perror("mkdir");
		exit(2);
	}
	FILE *fp = fopen("src_dir/ok.txt", "wb");
	if (!fp) {
		perror("fopen");
		exit(2);
	}
	fputs("ok\n", fp);
	fclose(fp);

	xar_t xw = xar_open(archive_path, WRITE);
	if (!xw) {
		fprintf(stderr, "FAIL: xar_open(WRITE) failed\n");
		exit(2);
	}
	xar_file_t fdir = xar_add(xw, "src_dir");
	xar_file_t fok = xar_add(xw, "src_dir/ok.txt");
	if (!fdir || !fok || xar_close(xw) != 0) {
		fprintf(stderr, "FAIL: creating sample archive failed\n");
		exit(2);
	}

	if (mkdir("out", 0755) != 0 || chdir("out") != 0) {
		perror("mkdir/chdir out");
		exit(2);
	}

	xar_t xr = xar_open(archive_path, READ);
	if (!xr) {
		fprintf(stderr, "FAIL: xar_open(READ) failed\n");
		exit(2);
	}

	struct err_record rec;
	memset(&rec, 0, sizeof(rec));
	xar_register_errhandler(xr, record_err, &rec);

	xar_file_t dir_node = xar_file_find(XAR(xr)->files, "src_dir");
	xar_file_t ok_node = xar_file_find(XAR(xr)->files, "src_dir/ok.txt");
	if (!dir_node || !ok_node) {
		fprintf(stderr, "FAIL: expected archive entries missing\n");
		failures++;
		goto done;
	}

	/* 1. Refused child ("..") under an unextracted valid parent directory:
	 * extracting the child must fail (-1), report a refused-path error, and
	 * must not create the parent directory on disk.
	 */
	xar_file_t bad_dotdot = make_node(dir_node, "..", "src_dir/..");
	xar_prop_set(bad_dotdot, "type", "file");
	memset(&rec, 0, sizeof(rec));
	int32_t rc = xar_extract(xr, bad_dotdot);
	if (rc != -1) {
		fprintf(stderr, "FAIL [extract-child-dotdot]: expected -1, got %d\n", rc);
		failures++;
	}
	if (rec.count == 0 || rec.last_err != XAR_ERR_ARCHIVE_EXTRACTION ||
	    strstr(rec.last_msg, "not allowed") == NULL) {
		fprintf(stderr, "FAIL [extract-child-dotdot]: expected refused-path error, count=%d err=%d msg=%s\n",
			rec.count, rec.last_err, rec.last_msg);
		failures++;
	}
	if (stat("src_dir", &sb) == 0) {
		fprintf(stderr, "FAIL [extract-child-dotdot]: parent directory should not be created\n");
		failures++;
	}
	xar_file_free(bad_dotdot);

	/* 2. Refused child with an empty name under a valid parent directory. */
	xar_file_t bad_empty_child = make_node(dir_node, "", "src_dir/");
	xar_prop_set(bad_empty_child, "type", "file");
	memset(&rec, 0, sizeof(rec));
	rc = xar_extract(xr, bad_empty_child);
	if (rc != -1) {
		fprintf(stderr, "FAIL [extract-empty-child]: expected -1, got %d\n", rc);
		failures++;
	}
	if (rec.count == 0 || rec.last_err != XAR_ERR_ARCHIVE_EXTRACTION ||
	    strstr(rec.last_msg, "not allowed") == NULL) {
		fprintf(stderr, "FAIL [extract-empty-child]: expected refused-path error, count=%d err=%d msg=%s\n",
			rec.count, rec.last_err, rec.last_msg);
		failures++;
	}
	xar_file_free(bad_empty_child);

	/* 3. Member whose ancestor has an empty name (realistic fspath with leading '/').
	 * Nested under a nonexistent directory so even unfixed code cannot write to '/'.
	 */
	xar_file_t empty_parent = make_node(NULL, "", "");
	xar_file_t empty_mid = make_node(empty_parent, "xar-nonexistent-dir", "/xar-nonexistent-dir");
	xar_file_t bad_abs = make_node(empty_mid, "child.txt", "/xar-nonexistent-dir/child.txt");
	xar_prop_set(bad_abs, "type", "file");
	memset(&rec, 0, sizeof(rec));
	rc = xar_extract(xr, bad_abs);
	if (rc != -1) {
		fprintf(stderr, "FAIL [extract-empty-parent]: expected -1, got %d\n", rc);
		failures++;
	}
	if (rec.count == 0 || rec.last_err != XAR_ERR_ARCHIVE_EXTRACTION ||
	    strstr(rec.last_msg, "not allowed") == NULL) {
		fprintf(stderr, "FAIL [extract-empty-parent]: expected refused-path error, count=%d err=%d msg=%s\n",
			rec.count, rec.last_err, rec.last_msg);
		failures++;
	}
	xar_file_free(bad_abs);
	xar_file_free(empty_mid);
	xar_file_free(empty_parent);

	/* 4. Normal member extracts cleanly. */
	memset(&rec, 0, sizeof(rec));
	rc = xar_extract(xr, ok_node);
	if (rc != 0 || rec.count != 0 || stat("src_dir/ok.txt", &sb) != 0) {
		fprintf(stderr, "FAIL [extract-normal]: rc=%d err_count=%d msg=%s\n",
			rc, rec.count, rec.last_msg);
		failures++;
	}

	/* 5. Member with missing name and NULL fspath must fail cleanly without crashing. */
	xar_file_t missing_name = make_node(NULL, NULL, NULL);
	memset(&rec, 0, sizeof(rec));
	rc = xar_extract(xr, missing_name);
	if (rc != -1) {
		fprintf(stderr, "FAIL [extract-null-name]: expected -1, got %d\n", rc);
		failures++;
	}
	if (rec.count == 0 || rec.last_err != XAR_ERR_ARCHIVE_EXTRACTION ||
	    strstr(rec.last_msg, "not allowed") == NULL) {
		fprintf(stderr, "FAIL [extract-null-name]: expected refused-path error, count=%d err=%d msg=%s\n",
			rec.count, rec.last_err, rec.last_msg);
		failures++;
	}
	xar_file_free(missing_name);

done:
	xar_close(xr);
	(void)chdir(orig_cwd);
	char p[PATH_MAX];
	snprintf(p, sizeof(p), "%s/out/src_dir/ok.txt", tmpdir);
	unlink(p);
	snprintf(p, sizeof(p), "%s/out/src_dir", tmpdir);
	rmdir(p);
	snprintf(p, sizeof(p), "%s/out", tmpdir);
	rmdir(p);
	snprintf(p, sizeof(p), "%s/src_dir/ok.txt", tmpdir);
	unlink(p);
	snprintf(p, sizeof(p), "%s/src_dir", tmpdir);
	rmdir(p);
	unlink(archive_path);
	rmdir(tmpdir);
}

int main(void) {
	test_safe_path_cases();
	test_extract_refused_paths();
	if (failures != 0) {
		fprintf(stderr, "FAILED (%d failures)\n", failures);
		return 1;
	}
	printf("PASS: test_safe_path\n");
	return 0;
}
