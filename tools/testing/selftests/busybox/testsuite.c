// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/busybox/testsuite.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * busybox's own testsuite, the one its release ships, run on this kernel
 * the way it ran on the build machine, in a chroot of the same tree with
 * the same environment: every test of it that passed there passes here,
 * but for the ones written down in tools/testing/selftests/busybox/
 * failures, each of which still does not pass here and passes there, so
 * the list says what is so and nothing more. a test the suite did not get
 * as far as here, which passed there, did not pass here. a test that
 * fails on the build machine too fails for the tree, not the kernel, and
 * is only counted, and one only this machine runs, which it does when
 * the machine is what the test asks for, has nothing to be held to.
 * this test is installed so only root may run it: the build machine ran
 * the suite as root of its namespace, and the suite writes beside itself.
 */

#include "../kselftest.h"

#define SUITE        "/usr/lib/busybox"
#define HOST         SUITE "/host.txt"
#define KNOWN        SUITE "/failures"
#define RESULTS      "/tmp/busybox-testsuite.txt"
#define RESULTS_MAX  2048
#define NAME_BYTES   192
#define KNOWN_MAX    128

/* what the build machine ran it with, and nothing else */
#define PATH_ENV     "PATH=/bin:/sbin:/usr/bin:/usr/sbin"
#define HOME_ENV     "HOME=/"

struct result {
    char c_said;                /* P, F, S or U, by the word it began with */
    char arr_name[NAME_BYTES];
};

static struct result s_arr_here[RESULTS_MAX];
static struct result s_arr_there[RESULTS_MAX];
static char s_arr_known[KNOWN_MAX][NAME_BYTES];
static bool s_arr_known_seen[KNOWN_MAX];
static int s_i_known;

static const char *const s_arr_words[] = {
    "PASS: ", "FAIL: ", "SKIPPED: ", "UNTESTED: ",
};

/* the results in a file of the testsuite's output, in the order it ran */
static int results_of(const char *str_path, struct result *p_out)
{
    char arr_line[NAME_BYTES + 16];
    int i_count = 0;
    FILE *p_file = fopen(str_path, "r");
    while (p_file != NULL && i_count < RESULTS_MAX
           && fgets(arr_line, sizeof arr_line, p_file) != NULL) {
        arr_line[strcspn(arr_line, "\n")] = '\0';
        for (size_t sz_at = 0;
             sz_at < sizeof s_arr_words / sizeof s_arr_words[0]; sz_at++) {
            size_t sz_word = strlen(s_arr_words[sz_at]);
            if (strncmp(arr_line, s_arr_words[sz_at], sz_word) == 0) {
                p_out[i_count].c_said = s_arr_words[sz_at][0];
                snprintf(p_out[i_count].arr_name, NAME_BYTES, "%s",
                         arr_line + sz_word);
                i_count++;
                break;
            }
        }
    }
    if (p_file != NULL) {
        fclose(p_file);
    }
    return (p_file != NULL) ? i_count : -1;
}

/* the list, a name to a line, and lines that start with # to say why */
static bool read_known(void)
{
    char arr_line[NAME_BYTES];
    FILE *p_file = fopen(KNOWN, "r");
    while (p_file != NULL && fgets(arr_line, sizeof arr_line, p_file) != NULL
           && s_i_known < KNOWN_MAX) {
        arr_line[strcspn(arr_line, "\n")] = '\0';
        if (arr_line[0] != '\0' && arr_line[0] != '#') {
            snprintf(s_arr_known[s_i_known++], NAME_BYTES, "%s", arr_line);
        }
    }
    if (p_file != NULL) {
        fclose(p_file);
    }
    return p_file != NULL;
}

static int known_at(const char *str_name)
{
    for (int i_at = 0; i_at < s_i_known; i_at++) {
        if (ksft_streq(s_arr_known[i_at], str_name)) {
            return i_at;
        }
    }
    return -1;
}

/* the suite's runner, from its own directory, its output into RESULTS */
static bool run_suite(void)
{
    pid_t i_pid = fork();
    if (i_pid == 0) {
        char *arr_env[] = { PATH_ENV, HOME_ENV, NULL };
        int i_out = open(RESULTS, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (i_out < 0 || chdir(SUITE "/testsuite") != 0) {
            _exit(127);
        }
        dup2(i_out, 1);
        dup2(i_out, 2);
        close(i_out);
        execle("/bin/sh", "sh", "./runtest", (char *)NULL, arr_env);
        _exit(127);
    }
    int i_status = 0;
    return i_pid > 0 && waitpid(i_pid, &i_status, 0) == i_pid
           && WIFEXITED(i_status) && WEXITSTATUS(i_status) != 127;
}

/*
 * the result there of the same test as one here: the first of that name
 * not matched already, so a name two tests share pairs off in the order
 * they ran, and a test one side ran and the other did not stands alone
 */
static bool s_arr_matched[RESULTS_MAX];

static const struct result *there_of(const char *str_name, int i_there)
{
    for (int i_at = 0; i_at < i_there; i_at++) {
        if (!s_arr_matched[i_at]
            && ksft_streq(s_arr_there[i_at].arr_name, str_name)) {
            s_arr_matched[i_at] = true;
            return &s_arr_there[i_at];
        }
    }
    return NULL;
}

static const char *said(char c_said)
{
    return (c_said == 'P') ? "passes" : (c_said == 'F') ? "fails"
         : (c_said == 'N') ? "does not run" : "is skipped";
}

static int s_i_new;
static int s_i_stale;

/*
 * one test, as it went here and there, N for a test one side did not
 * run: one that passes there and does not pass here has to be written
 * down, and one written down has to be that, and nothing else
 */
static void judge(const char *str_name, char c_here, char c_there)
{
    int i_known = known_at(str_name);
    if (i_known >= 0) {
        s_arr_known_seen[i_known] = true;
    }
    bool b_lost = c_there == 'P' && c_here != 'P';
    if (i_known >= 0 && !b_lost) {
        ksft_print_msg("written down, and %s here and %s there: %s\n",
                       said(c_here), said(c_there), str_name);
        s_i_stale++;
    } else if (i_known < 0 && b_lost) {
        ksft_print_msg("%s here and passes there: %s\n", said(c_here),
                       str_name);
        s_i_new++;
    }
}

int main(void)
{
    ksft_print_header();
    ksft_set_plan(3);

    bool b_ran = run_suite();
    int i_here = b_ran ? results_of(RESULTS, s_arr_here) : -1;
    int i_there = results_of(HOST, s_arr_there);
    bool b_known = read_known();
    bool b_whole = b_ran && i_here > 0 && i_there > 0 && b_known;
    if (!b_whole) {
        ksft_print_msg("%s\n", !b_ran ? "the suite's runner did not run"
                       : i_here <= 0 ? "it said no results here"
                       : i_there <= 0 ? "there are no results of the build "
                                        "machine's at " HOST
                       : "there is no list at " KNOWN);
    }
    ksft_test_result(b_whole,
                     "busybox's testsuite runs here, and says how each of "
                     "its tests went\n");

    int i_passed = 0;
    int i_both = 0;
    for (int i_at = 0; b_whole && i_at < i_here; i_at++) {
        const struct result *p_here = &s_arr_here[i_at];
        const struct result *p_there = there_of(p_here->arr_name, i_there);
        i_passed += (p_here->c_said == 'P') ? 1 : 0;
        if (p_there == NULL) {
            ksft_print_msg("%s here, and is not run there to be held to: "
                           "%s\n", said(p_here->c_said), p_here->arr_name);
            continue;
        }
        i_both += (p_here->c_said == 'F' && p_there->c_said == 'F') ? 1 : 0;
        judge(p_here->arr_name, p_here->c_said, p_there->c_said);
    }
    for (int i_at = 0; b_whole && i_at < i_there; i_at++) {
        if (!s_arr_matched[i_at]) {
            judge(s_arr_there[i_at].arr_name, 'N', s_arr_there[i_at].c_said);
        }
    }
    for (int i_at = 0; b_whole && i_at < s_i_known; i_at++) {
        if (!s_arr_known_seen[i_at]) {
            ksft_print_msg("written down, and run on neither side: %s\n",
                           s_arr_known[i_at]);
            s_i_stale++;
        }
    }
    ksft_print_msg("%d of %d passed here; %d written down; %d failed on "
                   "the build machine as well\n", i_passed, i_here,
                   s_i_known, i_both);
    ksft_test_result(b_whole && s_i_new == 0,
                     "every test of it that passes on the build machine "
                     "passes here, but the ones written down\n");
    ksft_test_result(b_whole && s_i_stale == 0,
                     "and every one written down does not pass here, and "
                     "passes there\n");
    ksft_finished();
}
