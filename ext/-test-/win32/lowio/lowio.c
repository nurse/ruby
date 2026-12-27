#include <ruby.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>

/* Use the underscored functions to bypass Ruby's Win32 wrappers. */
static VALUE
crt_set_text(VALUE self, VALUE fd, VALUE text)
{
    int old = _setmode(NUM2INT(fd), RTEST(text) ? _O_TEXT : _O_BINARY);
    if (old == -1) rb_sys_fail("_setmode");
    return old == _O_TEXT ? Qtrue : Qfalse;
}

static VALUE
crt_set_u8text(VALUE self, VALUE fd)
{
#ifdef _O_U8TEXT
    if (_setmode(NUM2INT(fd), _O_U8TEXT) != -1) return Qtrue;
    if (errno != EINVAL) rb_sys_fail("_setmode");
#endif
    return Qfalse;
}

/* This operates on a disposable file, before exhausting the CRT. */
static VALUE
crt_reports_u8text(VALUE self, VALUE fd)
{
#ifdef _O_U8TEXT
    if (RTEST(crt_set_u8text(self, fd))) {
        int old = _setmode(NUM2INT(fd), _O_BINARY);
        if (old == -1) rb_sys_fail("_setmode");
        return old == _O_U8TEXT ? Qtrue : Qfalse;
    }
#endif
    return Qfalse;
}

static VALUE
text_p(VALUE self, VALUE fd)
{
    return rb_w32_fd_is_text(NUM2INT(fd)) ? Qtrue : Qfalse;
}

static VALUE
crt_dup2(VALUE self, VALUE source, VALUE target)
{
    if (_dup2(NUM2INT(source), NUM2INT(target)) < 0) rb_sys_fail("_dup2");
    return Qnil;
}

static VALUE
crt_read(VALUE self, VALUE fd)
{
    char buf[16];
    int n = _read(NUM2INT(fd), buf, sizeof(buf));
    if (n < 0) rb_sys_fail("_read");
    return rb_str_new(buf, n);
}

/* Replace both ends of a Ruby pipe with a synchronous CRT pipe. */
static VALUE
crt_replace_pipe(VALUE self, VALUE reader, VALUE writer)
{
    int r = NUM2INT(reader), w = NUM2INT(writer), ends[2];
    if (_pipe(ends, 4096, _O_BINARY | _O_NOINHERIT) < 0) rb_sys_fail("_pipe");
    int ok = _dup2(ends[0], r) == 0 && _dup2(ends[1], w) == 0;
    int error = errno;
    _close(ends[0]);
    _close(ends[1]);
    if (!ok) rb_syserr_fail(error, "replace pipe");
    return Qnil;
}

static HANDLE
crt_handle(VALUE fd)
{
    intptr_t h = _get_osfhandle(NUM2INT(fd));
    if (h == -1) rb_sys_fail("_get_osfhandle");
    return (HANDLE)h;
}

static VALUE
crt_handle_value(VALUE self, VALUE fd)
{
    return ULL2NUM((uintptr_t)crt_handle(fd));
}

static VALUE
handle_value(VALUE self, VALUE fd)
{
    return ULL2NUM(rb_w32_get_osfhandle(NUM2INT(fd)));
}

static VALUE
crt_inheritable_p(VALUE self, VALUE fd)
{
    DWORD flags;
    if (!GetHandleInformation(crt_handle(fd), &flags)) {
        rb_raise(rb_eRuntimeError, "GetHandleInformation failed (%lu)", GetLastError());
    }
    return (flags & HANDLE_FLAG_INHERIT) ? Qtrue : Qfalse;
}

static VALUE
unwrap(VALUE fd)
{
    if (rb_w32_unwrap_io_handle(NUM2INT(fd)) < 0) rb_sys_fail("rb_w32_unwrap_io_handle");
    return Qnil;
}

static VALUE
with_wrap(VALUE self, VALUE fd)
{
    int copy = rb_w32_wrap_io_handle(crt_handle(fd), _O_RDONLY | _O_BINARY | _O_NOINHERIT);
    if (copy < 0) rb_sys_fail("rb_w32_wrap_io_handle");
    return rb_ensure(rb_yield, INT2NUM(copy), unwrap, INT2NUM(copy));
}

/* Exercise the real CRT descriptor limit in a disposable interpreter. */
enum { MAX_HELD_FDS = 8192 };
struct held_fds {
    int source;
    int count;
    int *fds;
};

static VALUE
fill_fds(VALUE arg)
{
    struct held_fds *held = (struct held_fds *)arg;
    while (held->count < MAX_HELD_FDS) {
        int fd = _dup(held->source);
        if (fd < 0) {
            if (errno != EMFILE) rb_sys_fail("_dup");
            return rb_yield(Qnil);
        }
        held->fds[held->count++] = fd;
    }
    rb_raise(rb_eRuntimeError, "CRT descriptor limit exceeded test bound");
}

static VALUE
release_fds(VALUE arg)
{
    struct held_fds *held = (struct held_fds *)arg;
    while (held->count) _close(held->fds[--held->count]);
    xfree(held->fds);
    return Qnil;
}

static VALUE
without_spare_fd(VALUE self, VALUE fd)
{
    struct held_fds held;
    held.source = NUM2INT(fd);
    held.count = 0;
    held.fds = ALLOC_N(int, MAX_HELD_FDS);
    return rb_ensure(fill_fds, (VALUE)&held, release_fds, (VALUE)&held);
}

/* Only used in a disposable launcher before spawning a fresh interpreter. */
static VALUE
clear_std_handles(VALUE self, VALUE mask)
{
    const DWORD ids[] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
    unsigned bits = NUM2UINT(mask);
    for (unsigned i = 0; i < 3; ++i) {
        if ((bits & (1U << i)) && !SetStdHandle(ids[i], NULL)) {
            rb_raise(rb_eRuntimeError, "SetStdHandle failed (%lu)", GetLastError());
        }
    }
    return Qnil;
}

void
Init_lowio(void)
{
    VALUE win32 = rb_define_module_under(rb_define_module("Bug"), "Win32");
    VALUE m = rb_define_module_under(win32, "LowIO");
    rb_define_module_function(m, "crt_set_text", crt_set_text, 2);
    rb_define_module_function(m, "crt_set_u8text", crt_set_u8text, 1);
    rb_define_module_function(m, "crt_reports_u8text?", crt_reports_u8text, 1);
    rb_define_module_function(m, "text?", text_p, 1);
    rb_define_module_function(m, "crt_dup2", crt_dup2, 2);
    rb_define_module_function(m, "crt_read", crt_read, 1);
    rb_define_module_function(m, "crt_replace_pipe", crt_replace_pipe, 2);
    rb_define_module_function(m, "crt_handle", crt_handle_value, 1);
    rb_define_module_function(m, "handle", handle_value, 1);
    rb_define_module_function(m, "crt_inheritable?", crt_inheritable_p, 1);
    rb_define_module_function(m, "without_spare_fd", without_spare_fd, 1);
    rb_define_module_function(m, "clear_std_handles", clear_std_handles, 1);
    rb_define_module_function(m, "with_wrap", with_wrap, 1);
}
