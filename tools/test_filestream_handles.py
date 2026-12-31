"""Check the 8028 file stream functions with a handle that is not open.

openfilestream() returns -1 for a file that does not exist. The other functions
must treat that value, a closed handle and an unknown one as an empty file and
must not read or write outside the stream table; an open handle works as before.
Contributed by zanac.

SPDX-License-Identifier: BSD-3-Clause
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

from native_sanitizers import sanitizer_environment
from test_historical_player import function

SOURCE = Path(os.environ.get('OBOR_TEST_SOURCE', Path(__file__).resolve().parents[1]))
FUNCTIONS = ('filestream_is_open', 'openbor_openfilestream', 'openbor_getfilestreamline',
             'openbor_getfilestreamargument', 'openbor_filestreamnextline',
             'openbor_getfilestreamposition', 'openbor_setfilestreamposition',
             'openbor_filestreamappend', 'openbor_createfilestream', 'openbor_savefilestream',
             'openbor_closefilestream')

HARNESS = r'''
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#define stricmp strcasecmp
#define MAX_BUFFER_LEN 512
#define MAX_SCRIPT_STRING_LENGTH 65535u
#define SCRIPT_VARIANT_CONVERSION_BUFFER_LENGTH 64
#define __realloc(p, n) p = realloc((p), sizeof(*(p))*((n)+1)); memset((p)+(n), 0, sizeof(*(p)));
typedef int LONG; typedef int HRESULT; typedef double DOUBLE; typedef char CHAR;
#define S_OK 0
#define E_FAIL (-1)
#define FAILED(x) ((x) < 0)
enum { VT_EMPTY, VT_INTEGER, VT_DECIMAL, VT_STR };
typedef struct { int vt; LONG lVal; DOUBLE dblVal; int strVal; } ScriptVariant;
typedef struct { const char *string; size_t length; } ScriptVariantStringView;
typedef struct { int pos; char *buf; size_t size; } s_filestream;
static s_filestream *filestreams; static int numfilestreams;

static char strings[256][64]; static int nstrings;
static int StrCache_Pop(int length)
{ if(length > 62) abort(); nstrings = (nstrings + 1) % 256; strings[nstrings][0] = 0; return nstrings; }
static char *StrCache_Get(int i) { return strings[i]; }
static void ScriptVariant_Clear(ScriptVariant *v) { v->vt = VT_EMPTY; }
static void ScriptVariant_ChangeType(ScriptVariant *v, int type) { v->vt = type; }
static HRESULT ScriptVariant_IntegerValue(ScriptVariant *v, LONG *out)
{ if(v->vt != VT_INTEGER) return E_FAIL; *out = v->lVal; return S_OK; }
static HRESULT ScriptVariant_GetStringView(ScriptVariant *v, char *b, size_t n, ScriptVariantStringView *view)
{ (void)b; (void)n; if(v->vt != VT_STR) return E_FAIL; view->string = StrCache_Get(v->strVal); view->length = strlen(view->string); return S_OK; }
static int readByte(char *buf) { return (unsigned char)buf[0]; }

/* Words between blanks; the real reader has its own tests. */
typedef enum { COMMAND_ARGUMENT_READ_END, COMMAND_ARGUMENT_READ_SUCCESS, COMMAND_ARGUMENT_READ_INVALID } e_command_argument_read_result;
typedef struct { const char *source; size_t source_length, length; } s_command_argument_view;
static e_command_argument_read_result command_argument_read(const char *line, size_t index, s_command_argument_view *view)
{
    for(;; index--) {
        line += strspn(line, " ");
        view->source = line; view->length = view->source_length = strcspn(line, " \r\n");
        if(!view->length) return COMMAND_ARGUMENT_READ_END;
        if(!index) return COMMAND_ARGUMENT_READ_SUCCESS;
        line += view->length;
    }
}
static int command_argument_copy(const s_command_argument_view *view, char *to, size_t capacity)
{ if(view->length >= capacity) return 0; memcpy(to, view->source, view->length); to[view->length] = 0; return 1; }

static int buffer_pakfile(const char *name, char **buf, size_t *size)
{
    static const char text[] = "alpha 12 2.5\r\nbeta 7\r\n";
    *buf = NULL; *size = 0;
    if(strcmp(name, "data/list.txt")) return 0;
    *buf = malloc(sizeof(text)); memcpy(*buf, text, sizeof(text)); *size = sizeof(text) - 1;
    return 1;
}
static int filestream_get_external_path(char *path, size_t n, const char *name, const char *folder)
{ (void)folder; return snprintf(path, n, "./%s", name) < (int)n; }
static int fileExists(const char *path) { return access(path, F_OK) == 0; }
static int dirExists(const char *path, int create) { (void)path; (void)create; return 1; }
FUNCTIONS_CODE

static int failures;
#define CHECK(x) do { if(!(x)) { failures++; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while(0)
static ScriptVariant ret;
static ScriptVariant *out;
static ScriptVariant num(LONG n) { ScriptVariant v = { VT_INTEGER, n, 0, 0 }; return v; }
static ScriptVariant str(const char *s) { ScriptVariant v = { VT_STR, 0, 0, 0 }; v.strVal = StrCache_Pop((int)strlen(s)); strcpy(StrCache_Get(v.strVal), s); return v; }
#define CALL(name, n, ...) (memset(&ret, 0, sizeof(ret)), out = &ret, openbor_##name( \
    (ScriptVariant *[]){ __VA_ARGS__ }, &out, (n)))
#define IS_INT(n) (out == &ret && ret.vt == VT_INTEGER && ret.lVal == (n))
#define IS_STR(s) (out == &ret && ret.vt == VT_STR && !strcmp(StrCache_Get(ret.strVal), (s)))

static void not_open(LONG handle)
{
    int count = numfilestreams;
    ScriptVariant h = num(handle), zero = num(0), one = num(1), text = str("more"), name = str("none.txt");
    ScriptVariant type[] = { str("string"), str("int"), str("float"), str("byte") };
    CHECK(CALL(getfilestreamline, 1, &h) == S_OK && IS_STR(""));
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &type[0]) == S_OK && IS_STR(""));
    CHECK(CALL(getfilestreamargument, 3, &h, &one, &type[1]) == S_OK && IS_INT(0));
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &type[2]) == S_OK && ret.vt == VT_DECIMAL && ret.dblVal == 0);
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &type[3]) == S_OK && IS_INT(0));
    CHECK(CALL(filestreamnextline, 1, &h) == S_OK);
    CHECK(CALL(setfilestreamposition, 2, &h, &one) == S_OK);
    CHECK(CALL(getfilestreamposition, 1, &h) == S_OK && IS_INT(0));
    CHECK(CALL(filestreamappend, 3, &h, &text, &one) == S_OK);
    CHECK(CALL(filestreamappend, 4, &h, &one, &one, &type[3]) == S_OK);
    CHECK(CALL(savefilestream, 2, &h, &name) == S_OK && access("none.txt", F_OK));
    CHECK(CALL(closefilestream, 1, &h) == S_OK);
    CHECK(numfilestreams == count);
}

int main(void)
{
    ScriptVariant missing = str("data/none.txt"), list = str("data/list.txt"), saved = str("saved.txt");
    ScriptVariant zero = num(0), one = num(1), two = num(2), h, made, text = str("gamma"), empty = str("");
    ScriptVariant string = str("string"), integer = str("int"), decimal = str("float"), byte = str("byte");

    not_open(-1); not_open(0); not_open(INT_MAX); not_open(INT_MIN);   /* no table yet */
    CHECK(CALL(openfilestream, 1, &missing) == S_OK && IS_INT(-1));
    not_open(ret.lVal); not_open(0);                                    /* the slot of the missing file is empty */

    CHECK(CALL(openfilestream, 1, &list) == S_OK && IS_INT(0)); h = num(0);
    not_open(-1); not_open(1);
    CHECK(CALL(getfilestreamline, 1, &h) == S_OK && IS_STR("alpha 12 2.5"));
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &string) == S_OK && IS_STR("alpha"));
    CHECK(CALL(getfilestreamargument, 3, &h, &one, &integer) == S_OK && IS_INT(12));
    CHECK(CALL(getfilestreamargument, 3, &h, &two, &decimal) == S_OK && ret.dblVal == 2.5);
    CHECK(CALL(filestreamnextline, 1, &h) == S_OK);
    CHECK(CALL(getfilestreamposition, 1, &h) == S_OK && IS_INT(14));
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &byte) == S_OK && IS_INT('b'));
    CHECK(CALL(setfilestreamposition, 2, &h, &two) == S_OK);
    CHECK(CALL(getfilestreamargument, 3, &h, &zero, &string) == S_OK && IS_STR("pha"));

    /* the first lines of a list that is not there, copied into a new file */
    CHECK(CALL(createfilestream, 0, NULL) == S_OK && IS_INT(1)); made = num(1);
    CHECK(CALL(openfilestream, 1, &missing) == S_OK && IS_INT(-1));
    CHECK(CALL(filestreamappend, 3, &made, &empty, &one) == S_OK);
    CHECK(CALL(filestreamappend, 3, &made, &text, &one) == S_OK && !strcmp(filestreams[1].buf, " gamma "));
    CHECK(CALL(savefilestream, 2, &made, &saved) == S_OK && !access("saved.txt", F_OK));
    CHECK(CALL(openfilestream, 2, &saved, &one) == S_OK && IS_INT(2));

    CHECK(CALL(closefilestream, 1, &h) == S_OK && !filestreams[0].buf);
    not_open(0);                                                        /* closed */
    CHECK(CALL(openfilestream, 1, &list) == S_OK && IS_INT(0));         /* and used again */
    while(numfilestreams) free(filestreams[--numfilestreams].buf);
    free(filestreams);
    puts(failures ? "FAIL" : "PASS");
    return failures != 0;
}
'''


class FilestreamHandleTests(unittest.TestCase):
    def test_a_handle_that_is_not_open_reads_as_an_empty_file(self):
        script = (SOURCE / 'src/engines/8028/openborscript.c').read_text(encoding='latin1')
        code = HARNESS.replace('FUNCTIONS_CODE', '\n'.join(function(script, name) for name in FUNCTIONS))
        cc = shlex.split(os.environ.get('HOST_CC', os.environ.get('CC', 'cc')))
        with tempfile.TemporaryDirectory(prefix='filestream-handles-') as folder:
            work = Path(folder)
            (work / 'probe.c').write_text(code)
            built = subprocess.run(cc + ['-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-result',
                                         '-Wno-multistatement-macros', '-Wno-unknown-warning-option',
                                         '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                         'probe.c', '-o', 'probe'],
                                   cwd=folder, capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            run = subprocess.run([str(work / 'probe')], cwd=folder, capture_output=True, text=True,
                                 timeout=60, env=sanitizer_environment())
        self.assertEqual((run.returncode, run.stdout.split()[-1:]), (0, ['PASS']), run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
