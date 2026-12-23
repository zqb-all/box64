// SPDX-License-Identifier: MIT
// Hand-written wrappers for entry points the generator cannot express, i.e. struct-by-value (Py_complex) and va_list.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "debug.h"
#include "wrapper.h"
#include "bridge.h"
#include "librarian/library_private.h"
#include "x64emu.h"
#include "emu/x64emu_private.h"
#include "box64context.h"
#include "elfloader.h"
#include "myalign.h"
#include "callback.h"

// Populated by wrappedlibpython.c's CUSTOM_INIT.
extern void* libpy_handle;

static void* lpx(const char* name)
{
    void* f = libpy_handle ? dlsym(libpy_handle, name) : NULL;
    if (!f)
        f = GetNativeSymbolUnversioned(NULL, name);
    return f;
}

// Py_complex is { double real, imag }, box64's letters cannot describe its ABI.
typedef struct {
    double real, imag;
} py_complex_t;

// Real part is the return value; imag goes into xmm1.
EXPORT double my_PyComplex_AsCComplex(x64emu_t* emu, void* op)
{
    static py_complex_t (*real)(void*) = NULL;
    if (!real) real = (py_complex_t (*)(void*))lpx("PyComplex_AsCComplex");
    py_complex_t v = real(op);
    getXMM(emu, 1)->d[0] = v.imag;
    return v.real;
}

EXPORT void* my_PyComplex_FromCComplex(x64emu_t* emu, double re, double im)
{
    (void)emu;
    static void* (*real)(py_complex_t) = NULL;
    if (!real) real = (void* (*)(py_complex_t))lpx("PyComplex_FromCComplex");
    py_complex_t v = { re, im };
    return real(v);
}

// The guest va_list describes the x86_64 register save area, translate it for the host.
EXPORT void* my_PyUnicode_FromFormatV(x64emu_t* emu, void* format, x64_va_list_t va)
{
    static void* (*real)(const char*, va_list) = NULL;
    if (!real) real = (void* (*)(const char*, va_list))lpx("PyUnicode_FromFormatV");
#ifdef CONVERT_VALIST
    CONVERT_VALIST(va);
#else
    myStackAlignValist(emu, (const char*)format, emu->scratch, va);
    PREPARE_VALIST;
#endif
    return real((const char*)format, VARARGS);
}

extern void* py_guest_converter(void* fnc);

// PyArg formats describe pointers, even for floating-point outputs. Each
// unit consumes one pointer, with an extra one for #, !, & and the e prefix.
static int py_parse_keywords(int (*parse)(void*, void*, const char*, char**, va_list),
                             void* args, void* kwargs, const char* fmt, char** names, x64_va_list_t va)
{
    size_t len = strcspn(fmt, ":;");
    void* values[len + 1];
    unsigned int gp = va->gp_offset;
    void** stack = va->overflow_arg_area;
    size_t n = 0;
    for (size_t i = 0; i < len; ++i) {
        if (strchr("()|$* \t,", fmt[i]))
            continue;
        void* value;
        if (gp < X64_VA_MAX_REG) {
            memcpy(&value, (char*)va->reg_save_area + gp, sizeof(value));
            gp += sizeof(value);
        } else {
            value = *stack++;
        }
        if (fmt[i] == 'O' && fmt[i + 1] == '&')
            value = py_guest_converter(value);
        values[n++] = value;
    }
    CREATE_SYSV_VALIST((void*)values);
    return parse(args, kwargs, fmt, names, VARARGS);
}

EXPORT int my_PyArg_VaParseTupleAndKeywords(x64emu_t* emu, void* args, void* kwargs, void* format, void* kwlist, x64_va_list_t va)
{
    static int (*real)(void*, void*, const char*, char**, va_list) = NULL;
    if (!real) real = (int (*)(void*, void*, const char*, char**, va_list))lpx("PyArg_VaParseTupleAndKeywords");
    return py_parse_keywords(real, args, kwargs, format, kwlist, va);
}

EXPORT void* my_PyErr_FormatV(x64emu_t* emu, void* exception, void* format, x64_va_list_t va)
{
    static void* (*real)(void*, const char*, va_list) = NULL;
    if (!real) real = (void* (*)(void*, const char*, va_list))lpx("PyErr_FormatV");
#ifdef CONVERT_VALIST
    CONVERT_VALIST(va);
#else
    myStackAlignValist(emu, (const char*)format, emu->scratch, va);
    PREPARE_VALIST;
#endif
    return real(exception, (const char*)format, VARARGS);
}

EXPORT int my_PyOS_vsnprintf(x64emu_t* emu, char* buf, size_t size, void* format, x64_va_list_t va)
{
    static int (*real)(char*, size_t, const char*, va_list) = NULL;
    if (!real) real = (int (*)(char*, size_t, const char*, va_list))lpx("PyOS_vsnprintf");
#ifdef CONVERT_VALIST
    CONVERT_VALIST(va);
#else
    myStackAlignValist(emu, (const char*)format, emu->scratch, va);
    PREPARE_VALIST;
#endif
    return real(buf, size, (const char*)format, VARARGS);
}

EXPORT int my__PyArg_VaParseTupleAndKeywords_SizeT(x64emu_t* emu, void* args, void* kwargs, void* format, void* kwlist, x64_va_list_t va)
{
    static int (*real)(void*, void*, const char*, char**, va_list) = NULL;
    if (!real) real = (int (*)(void*, void*, const char*, char**, va_list))lpx("_PyArg_VaParseTupleAndKeywords_SizeT");
    return py_parse_keywords(real, args, kwargs, format, kwlist, va);
}

EXPORT double my__Py_c_pow(x64emu_t* emu, double ar, double ai, double br, double bi)
{
    static py_complex_t (*real)(py_complex_t, py_complex_t) = NULL;
    if (!real) real = (py_complex_t (*)(py_complex_t, py_complex_t))lpx("_Py_c_pow");
    py_complex_t v = real((py_complex_t){ar, ai}, (py_complex_t){br, bi});
    getXMM(emu, 1)->d[0] = v.imag;
    return v.real;
}
