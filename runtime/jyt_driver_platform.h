// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_DRIVER_PLATFORM_H
#define JYT_DRIVER_PLATFORM_H

/*
 * Cross-platform zero-shell OS abstraction for the native Hey CLI & compiler driver.
 * Supports:
 *   - macOS (_NSGetExecutablePath, Mach-O)
 *   - Linux (/proc/self/exe, glibc & musl)
 *   - FreeBSD / NetBSD / DragonFly / OpenBSD (sysctl KERN_PROC_PATHNAME)
 *   - Windows Win32 (GetModuleFileNameW, CreateProcessW, WaitForSingleObject,
 *     GetExitCodeProcess) — both with <windows.h> (MSVC / MinGW-w64) and in
 *     SDK-free cross-compile syntax/object mode (-target x86_64-pc-windows-msvc).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

#if defined(_WIN32) && !__has_include(<windows.h>)
#define JYT_DRIVER_WIN32_NOSDK 1
#else
#define JYT_DRIVER_WIN32_NOSDK 0
#endif

#if JYT_DRIVER_WIN32_NOSDK
/*
 * Minimal UCRT + Kernel32 declarations for SDK-free cross-compilation checks
 * (`clang -target x86_64-pc-windows-msvc -Wall -Wextra -Werror -std=c11 -c`).
 */
#include <stdarg.h>

typedef struct _JYT_CRT_FILE FILE;
extern int *_errno(void);
#define errno (*_errno())
#define EINTR 4
#define EEXIST 17
#define ENOENT 2

extern FILE *__acrt_iob_func(unsigned index);
#define stdin  (__acrt_iob_func(0))
#define stdout (__acrt_iob_func(1))
#define stderr (__acrt_iob_func(2))

void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
void abort(void);
void exit(int status);
void _exit(int status);
int atexit(void (*func)(void));
char *getenv(const char *name);
int _putenv_s(const char *name, const char *value);
void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *));

size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memchr(const void *s, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
int fputs(const char *s, FILE *stream);
int fputc(int c, FILE *stream);
char *strerror(int errnum);
long strtol(const char *nptr, char **endptr, int base);
long long strtoll(const char *nptr, char **endptr, int base);

#ifndef SEEK_SET
#define SEEK_SET 0
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif
FILE *fopen(const char *path, const char *mode);
int fclose(FILE *fp);
int fseek(FILE *stream, long offset, int whence);
long ftell(FILE *stream);
size_t fread(void *ptr, size_t size, size_t nmemb, FILE *fp);
size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *fp);
int fflush(FILE *fp);
int fprintf(FILE *stream, const char *fmt, ...);
int printf(const char *fmt, ...);
int snprintf(char *str, size_t size, const char *fmt, ...);
int vsnprintf(char *str, size_t size, const char *fmt, va_list ap);
int remove(const char *path);
int rename(const char *oldpath, const char *newpath);

typedef unsigned short wchar_t_win;
#define JYT_WCHAR unsigned short
typedef void *HANDLE;
typedef unsigned long DWORD;
typedef int BOOL;
typedef unsigned int UINT;

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INFINITE 0xFFFFFFFFUL
#define CP_UTF8 65001U
#define FILE_ATTRIBUTE_INVALID 0xFFFFFFFFUL
#define FILE_ATTRIBUTE_DIRECTORY 0x00000010UL
#define FILE_ATTRIBUTE_REPARSE_POINT 0x00000400UL
#define MOVEFILE_REPLACE_EXISTING 0x00000001UL
#define MOVEFILE_WRITE_THROUGH 0x00000008UL
#define GENERIC_READ 0x80000000UL
#define GENERIC_WRITE 0x40000000UL
#define FILE_SHARE_READ 0x00000001UL
#define FILE_SHARE_WRITE 0x00000002UL
#define CREATE_ALWAYS 2UL
#define OPEN_EXISTING 3UL
#define FILE_ATTRIBUTE_NORMAL 0x00000080UL
#define STARTF_USESTDHANDLES 0x00000100UL
#define HANDLE_FLAG_INHERIT 0x00000001UL
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)

typedef struct {
  DWORD nLength;
  void *lpSecurityDescriptor;
  BOOL bInheritHandle;
} SECURITY_ATTRIBUTES;

typedef struct {
  DWORD cb;
  JYT_WCHAR *lpReserved;
  JYT_WCHAR *lpDesktop;
  JYT_WCHAR *lpTitle;
  DWORD dwX;
  DWORD dwY;
  DWORD dwXSize;
  DWORD dwYSize;
  DWORD dwXCountChars;
  DWORD dwYCountChars;
  DWORD dwFillAttribute;
  DWORD dwFlags;
  unsigned short wShowWindow;
  unsigned short cbReserved2;
  unsigned char *lpReserved2;
  HANDLE hStdInput;
  HANDLE hStdOutput;
  HANDLE hStdError;
} STARTUPINFOW;

typedef struct {
  HANDLE hProcess;
  HANDLE hThread;
  DWORD dwProcessId;
  DWORD dwThreadId;
} PROCESS_INFORMATION;

typedef struct {
  DWORD dwLowDateTime;
  DWORD dwHighDateTime;
} FILETIME;

typedef struct {
  DWORD dwFileAttributes;
  FILETIME ftCreationTime;
  FILETIME ftLastAccessTime;
  FILETIME ftLastWriteTime;
  DWORD nFileSizeHigh;
  DWORD nFileSizeLow;
} WIN32_FILE_ATTRIBUTE_DATA;

typedef struct {
  DWORD dwFileAttributes;
  FILETIME ftCreationTime;
  FILETIME ftLastAccessTime;
  FILETIME ftLastWriteTime;
  DWORD nFileSizeHigh;
  DWORD nFileSizeLow;
  DWORD dwReserved0;
  DWORD dwReserved1;
  JYT_WCHAR cFileName[260];
  JYT_WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW;

typedef enum {
  GetFileExInfoStandard = 0
} GET_FILEEX_INFO_LEVELS;

typedef long long time_t;
time_t time(time_t *tloc);
#define SEEK_SET 0
#define _O_RDONLY 0x0000
#define _O_BINARY 0x8000
int _open(const char *path, int flags, ...);
int _read(int fd, void *buf, unsigned int count);
long _lseek(int fd, long offset, int origin);
int _close(int fd);

struct stat {
  unsigned int st_mode;
  long long st_size;
  long long st_mtime;
  long long st_ctime;
  unsigned int st_dev;
  unsigned short st_ino;
};
#define S_IFMT   0xF000U
#define S_IFDIR  0x4000U
#define S_IFREG  0x8000U
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
int stat(const char *path, struct stat *buf);
int _access(const char *path, int mode);
char *_getcwd(char *buf, int maxlen);
int _chdir(const char *path);

__declspec(dllimport) int __stdcall MultiByteToWideChar(UINT cp, DWORD flags, const char *src, int src_len, JYT_WCHAR *dst, int dst_len);
__declspec(dllimport) int __stdcall WideCharToMultiByte(UINT cp, DWORD flags, const JYT_WCHAR *src, int src_len, char *dst, int dst_len, const char *def, BOOL *used_def);
__declspec(dllimport) DWORD __stdcall GetModuleFileNameW(HANDLE mod, JYT_WCHAR *buf, DWORD size);
__declspec(dllimport) DWORD __stdcall GetFullPathNameW(const JYT_WCHAR *file, DWORD len, JYT_WCHAR *buf, JYT_WCHAR **file_part);
__declspec(dllimport) DWORD __stdcall GetFileAttributesW(const JYT_WCHAR *path);
__declspec(dllimport) BOOL __stdcall GetFileAttributesExW(const JYT_WCHAR *path, GET_FILEEX_INFO_LEVELS level, void *info);
__declspec(dllimport) BOOL __stdcall CreateDirectoryW(const JYT_WCHAR *path, SECURITY_ATTRIBUTES *sa);
__declspec(dllimport) BOOL __stdcall RemoveDirectoryW(const JYT_WCHAR *path);
__declspec(dllimport) BOOL __stdcall DeleteFileW(const JYT_WCHAR *path);
__declspec(dllimport) BOOL __stdcall MoveFileExW(const JYT_WCHAR *src, const JYT_WCHAR *dst, DWORD flags);
__declspec(dllimport) DWORD __stdcall GetTempPathW(DWORD len, JYT_WCHAR *buf);
__declspec(dllimport) DWORD __stdcall GetCurrentProcessId(void);
__declspec(dllimport) HANDLE __stdcall FindFirstFileW(const JYT_WCHAR *pattern, WIN32_FIND_DATAW *data);
__declspec(dllimport) BOOL __stdcall FindNextFileW(HANDLE find, WIN32_FIND_DATAW *data);
__declspec(dllimport) BOOL __stdcall FindClose(HANDLE find);
__declspec(dllimport) HANDLE __stdcall CreateFileW(const JYT_WCHAR *path, DWORD access, DWORD share, SECURITY_ATTRIBUTES *sa, DWORD disp, DWORD flags, HANDLE tmpl);
__declspec(dllimport) BOOL __stdcall ReadFile(HANDLE file, void *buf, DWORD len, DWORD *read_out, void *overlapped);
__declspec(dllimport) BOOL __stdcall CreatePipe(HANDLE *read_pipe, HANDLE *write_pipe, SECURITY_ATTRIBUTES *sa, DWORD size);
__declspec(dllimport) BOOL __stdcall SetHandleInformation(HANDLE obj, DWORD mask, DWORD flags);
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD std_handle);
__declspec(dllimport) BOOL __stdcall CreateProcessW(const JYT_WCHAR *app, JYT_WCHAR *cmd, SECURITY_ATTRIBUTES *pa, SECURITY_ATTRIBUTES *ta, BOOL inherit, DWORD flags, void *env, const JYT_WCHAR *cwd, STARTUPINFOW *si, PROCESS_INFORMATION *pi);
__declspec(dllimport) DWORD __stdcall WaitForSingleObject(HANDLE handle, DWORD ms);
__declspec(dllimport) BOOL __stdcall GetExitCodeProcess(HANDLE proc, DWORD *code);
__declspec(dllimport) BOOL __stdcall CloseHandle(HANDLE handle);
__declspec(dllimport) void __stdcall ExitProcess(UINT code);

#else /* Standard C11 + OS headers */

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#define JYT_WCHAR wchar_t
#ifndef FILE_ATTRIBUTE_INVALID
#define FILE_ATTRIBUTE_INVALID INVALID_FILE_ATTRIBUTES
#endif
#else
#include <dirent.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
#include <sys/sysctl.h>
#endif
extern char **environ;
#endif

#endif /* JYT_DRIVER_WIN32_NOSDK */

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static inline char *jyt_os_strdup(const char *value) {
  if (value == NULL) {
    return NULL;
  }
  size_t size = strlen(value) + 1U;
  char *copy = (char *)malloc(size);
  if (copy != NULL) {
    memcpy(copy, value, size);
  }
  return copy;
}

static inline char *jyt_os_strndup(const char *value, size_t length) {
  if (value == NULL) {
    return NULL;
  }
  char *copy = (char *)malloc(length + 1U);
  if (copy != NULL) {
    memcpy(copy, value, length);
    copy[length] = '\0';
  }
  return copy;
}

static inline bool jyt_os_is_sep(char ch) {
#ifdef _WIN32
  return ch == '/' || ch == '\\';
#else
  return ch == '/';
#endif
}

static inline void jyt_os_normalize_slashes(char *path) {
#ifdef _WIN32
  if (path == NULL) {
    return;
  }
  for (size_t i = 0; path[i] != '\0'; i++) {
    if (path[i] == '\\') {
      path[i] = '/';
    }
  }
#else
  (void)path;
#endif
}

static inline const char *jyt_os_basename(const char *path) {
  if (path == NULL) {
    return "";
  }
  const char *last = path;
  for (const char *p = path; *p != '\0'; p++) {
    if (jyt_os_is_sep(*p) && p[1] != '\0') {
      last = p + 1;
    }
  }
  return last;
}

static inline char *jyt_os_join(const char *left, const char *right) {
  if (left == NULL || left[0] == '\0') {
    return jyt_os_strdup(right != NULL ? right : "");
  }
  if (right == NULL || right[0] == '\0') {
    return jyt_os_strdup(left);
  }
  size_t left_size = strlen(left);
  size_t right_size = strlen(right);
  bool need_sep = !jyt_os_is_sep(left[left_size - 1U]);
  size_t total = left_size + (need_sep ? 1U : 0U) + right_size + 1U;
  char *joined = (char *)malloc(total);
  if (joined == NULL) {
    return NULL;
  }
  memcpy(joined, left, left_size);
  size_t off = left_size;
  if (need_sep) {
    joined[off++] = '/';
  }
  memcpy(joined + off, right, right_size);
  joined[off + right_size] = '\0';
  return joined;
}

static inline char *jyt_os_parent(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return jyt_os_strdup(".");
  }
  char *copy = jyt_os_strdup(path);
  if (copy == NULL) {
    return NULL;
  }
  jyt_os_normalize_slashes(copy);
  size_t len = strlen(copy);
  while (len > 1U && copy[len - 1U] == '/') {
#ifdef _WIN32
    if (len == 3U && copy[1] == ':') {
      break;
    }
#endif
    copy[--len] = '\0';
  }
  char *slash = strrchr(copy, '/');
  if (slash == NULL) {
    free(copy);
    return jyt_os_strdup(".");
  }
#ifdef _WIN32
  if (slash == copy + 2 && copy[1] == ':') {
    slash[1] = '\0';
    return copy;
  }
#endif
  if (slash == copy) {
    slash[1] = '\0';
  } else {
    *slash = '\0';
  }
  return copy;
}

static inline const char *jyt_os_host_target_name(void) {
#if defined(_WIN32)
  return "windows-x64";
#elif defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
  return "darwin-arm64";
#else
  return "darwin-x64";
#endif
#else
#if defined(__aarch64__) || defined(__arm64__)
  return "linux-arm64";
#else
  return "linux-x64";
#endif
#endif
}

static inline bool jyt_os_host_is_darwin(void) {
#if defined(__APPLE__)
  return true;
#else
  return false;
#endif
}

static inline bool jyt_os_host_is_linux(void) {
#if defined(__linux__)
  return true;
#else
  return false;
#endif
}

static inline bool jyt_os_host_is_windows(void) {
#if defined(_WIN32)
  return true;
#else
  return false;
#endif
}

#ifdef _WIN32
static inline JYT_WCHAR *jyt_os_utf8_to_wide(const char *utf8) {
  if (utf8 == NULL) {
    return NULL;
  }
  int needed = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
  if (needed <= 0) {
    return NULL;
  }
  JYT_WCHAR *wide = (JYT_WCHAR *)malloc((size_t)needed * sizeof(JYT_WCHAR));
  if (wide == NULL) {
    return NULL;
  }
  if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, needed) <= 0) {
    free(wide);
    return NULL;
  }
  return wide;
}

static inline char *jyt_os_wide_to_utf8(const JYT_WCHAR *wide) {
  if (wide == NULL) {
    return NULL;
  }
  int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
  if (needed <= 0) {
    return NULL;
  }
  char *utf8 = (char *)malloc((size_t)needed);
  if (utf8 == NULL) {
    return NULL;
  }
  if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, needed, NULL, NULL) <= 0) {
    free(utf8);
    return NULL;
  }
  jyt_os_normalize_slashes(utf8);
  return utf8;
}
#endif

static inline char *jyt_os_realpath_or_copy(const char *path) {
  if (path == NULL) {
    return NULL;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath != NULL) {
    JYT_WCHAR wfull[PATH_MAX];
    DWORD got = GetFullPathNameW(wpath, PATH_MAX, wfull, NULL);
    free(wpath);
    if (got > 0 && got < PATH_MAX) {
      char *out = jyt_os_wide_to_utf8(wfull);
      if (out != NULL) {
        return out;
      }
    }
  }
  char *dup = jyt_os_strdup(path);
  jyt_os_normalize_slashes(dup);
  return dup;
#else
  char resolved[PATH_MAX];
  if (realpath(path, resolved) != NULL) {
    return jyt_os_strdup(resolved);
  }
  return jyt_os_strdup(path);
#endif
}

static inline char *jyt_os_getcwd(void) {
#ifdef _WIN32
  char buf[PATH_MAX];
  if (_getcwd(buf, (int)sizeof(buf)) != NULL) {
    jyt_os_normalize_slashes(buf);
    return jyt_os_strdup(buf);
  }
  return jyt_os_strdup(".");
#else
  char buf[PATH_MAX];
  if (getcwd(buf, sizeof(buf)) != NULL) {
    return jyt_os_strdup(buf);
  }
  return jyt_os_strdup(".");
#endif
}

static inline int jyt_os_chdir(const char *path) {
#ifdef _WIN32
  return _chdir(path);
#else
  return chdir(path);
#endif
}

static inline char *jyt_os_abs_path(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return jyt_os_getcwd();
  }
  if (path[0] == '/') {
    return jyt_os_strdup(path);
  }
#ifdef _WIN32
  if ((path[0] != '\0' && path[1] == ':') || path[0] == '\\') {
    char *copy = jyt_os_strdup(path);
    jyt_os_normalize_slashes(copy);
    return copy;
  }
#endif
  char *cwd = jyt_os_getcwd();
  if (cwd == NULL) {
    return NULL;
  }
  char *joined = jyt_os_join(cwd, path);
  free(cwd);
  return joined;
}

static inline bool jyt_os_is_file(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath == NULL) {
    return false;
  }
  DWORD attrs = GetFileAttributesW(wpath);
  free(wpath);
  return attrs != FILE_ATTRIBUTE_INVALID && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
  struct stat st;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

static inline bool jyt_os_is_dir(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath == NULL) {
    return false;
  }
  DWORD attrs = GetFileAttributesW(wpath);
  free(wpath);
  return attrs != FILE_ATTRIBUTE_INVALID && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static inline char *jyt_os_resolve_exec_candidate(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return NULL;
  }
#ifdef _WIN32
  if (jyt_os_is_file(path)) {
    return jyt_os_strdup(path);
  }
  size_t len = strlen(path);
  if (len < 4U || (strcmp(path + len - 4U, ".exe") != 0 && strcmp(path + len - 4U, ".EXE") != 0)) {
    char *with_exe = (char *)malloc(len + 5U);
    if (with_exe != NULL) {
      memcpy(with_exe, path, len);
      memcpy(with_exe + len, ".exe", 5U);
      if (jyt_os_is_file(with_exe)) {
        return with_exe;
      }
      free(with_exe);
    }
  }
  return NULL;
#else
  struct stat st;
  if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0) {
    return jyt_os_strdup(path);
  }
  return NULL;
#endif
}

static inline bool jyt_os_is_executable(const char *path) {
  char *resolved = jyt_os_resolve_exec_candidate(path);
  if (resolved != NULL) {
    free(resolved);
    return true;
  }
  return false;
}

/*
 * Resolves the running executable's real filesystem path using native kernel APIs:
 *   - macOS:          _NSGetExecutablePath + realpath
 *   - Linux:          readlink("/proc/self/exe") + realpath
 *   - FreeBSD:        sysctl CTL_KERN KERN_PROC KERN_PROC_PATHNAME -1 + realpath
 *   - NetBSD:         sysctl KERN_PROC_ARGS KERN_PROC_PATHNAME / /proc/curproc/exe
 *   - Windows:        GetModuleFileNameW(NULL, ...)
 *   - Fallback:       argv0 resolved against cwd / PATH
 */
static inline char *jyt_os_executable_path(const char *argv0) {
#if defined(_WIN32)
  JYT_WCHAR wbuf[PATH_MAX];
  DWORD wlen = GetModuleFileNameW(NULL, wbuf, PATH_MAX);
  if (wlen > 0 && wlen < PATH_MAX) {
    char *out = jyt_os_wide_to_utf8(wbuf);
    if (out != NULL) {
      return out;
    }
  }
  return jyt_os_strdup(argv0 != NULL ? argv0 : "hey.exe");
#else
  char resolved[PATH_MAX];
#if defined(__APPLE__)
  char raw_buf[PATH_MAX];
  uint32_t raw_size = (uint32_t)sizeof(raw_buf);
  if (_NSGetExecutablePath(raw_buf, &raw_size) == 0) {
    if (realpath(raw_buf, resolved) != NULL) {
      return jyt_os_strdup(resolved);
    }
    return jyt_os_strdup(raw_buf);
  } else if (raw_size > sizeof(raw_buf)) {
    char *dyn_buf = (char *)malloc((size_t)raw_size);
    if (dyn_buf != NULL) {
      if (_NSGetExecutablePath(dyn_buf, &raw_size) == 0) {
        if (realpath(dyn_buf, resolved) != NULL) {
          free(dyn_buf);
          return jyt_os_strdup(resolved);
        }
        return dyn_buf;
      }
      free(dyn_buf);
    }
  }
#elif defined(__linux__)
  ssize_t link_len = readlink("/proc/self/exe", resolved, sizeof(resolved) - 1U);
  if (link_len > 0) {
    resolved[link_len] = '\0';
    char canon[PATH_MAX];
    if (realpath(resolved, canon) != NULL) {
      return jyt_os_strdup(canon);
    }
    return jyt_os_strdup(resolved);
  }
#elif defined(__FreeBSD__) || defined(__DragonFly__)
  int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
  size_t cb = sizeof(resolved);
  if (sysctl(mib, 4, resolved, &cb, NULL, 0) == 0 && cb > 0) {
    char canon[PATH_MAX];
    if (realpath(resolved, canon) != NULL) {
      return jyt_os_strdup(canon);
    }
    return jyt_os_strdup(resolved);
  }
#elif defined(__NetBSD__)
  int mib[4] = { CTL_KERN, KERN_PROC_ARGS, -1, KERN_PROC_PATHNAME };
  size_t cb = sizeof(resolved);
  if (sysctl(mib, 4, resolved, &cb, NULL, 0) == 0 && cb > 0) {
    char canon[PATH_MAX];
    if (realpath(resolved, canon) != NULL) {
      return jyt_os_strdup(canon);
    }
    return jyt_os_strdup(resolved);
  }
#endif
  if (argv0 == NULL || argv0[0] == '\0') {
    return jyt_os_strdup("hey");
  }
  if (realpath(argv0, resolved) != NULL) {
    return jyt_os_strdup(resolved);
  }
  if (strchr(argv0, '/') != NULL) {
    char *abs_cand = jyt_os_abs_path(argv0);
    if (abs_cand != NULL) {
      if (realpath(abs_cand, resolved) != NULL) {
        free(abs_cand);
        return jyt_os_strdup(resolved);
      }
      return abs_cand;
    }
  }
  const char *path_env = getenv("PATH");
  if (path_env != NULL) {
    const char *cursor = path_env;
    while (*cursor != '\0') {
      const char *colon = strchr(cursor, ':');
      size_t seg_len = colon != NULL ? (size_t)(colon - cursor) : strlen(cursor);
      char *dir = seg_len == 0 ? jyt_os_strdup(".") : jyt_os_strndup(cursor, seg_len);
      if (dir != NULL) {
        char *cand = jyt_os_join(dir, argv0);
        free(dir);
        if (cand != NULL) {
          if (access(cand, X_OK) == 0) {
            if (realpath(cand, resolved) != NULL) {
              free(cand);
              return jyt_os_strdup(resolved);
            }
            return cand;
          }
          free(cand);
        }
      }
      if (colon == NULL) {
        break;
      }
      cursor = colon + 1;
    }
  }
  return jyt_os_strdup(argv0);
#endif
}

static inline char *jyt_os_which(const char *tool) {
  if (tool == NULL || tool[0] == '\0') {
    return NULL;
  }
  for (const char *p = tool; *p != '\0'; p++) {
    if (jyt_os_is_sep(*p)) {
      return jyt_os_resolve_exec_candidate(tool);
    }
  }
  const char *path_env = getenv("PATH");
  if (path_env == NULL || path_env[0] == '\0') {
    return NULL;
  }
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  const char *cursor = path_env;
  while (*cursor != '\0') {
    const char *delim = strchr(cursor, sep);
    size_t seg_len = delim != NULL ? (size_t)(delim - cursor) : strlen(cursor);
    char *dir = seg_len == 0 ? jyt_os_strdup(".") : jyt_os_strndup(cursor, seg_len);
    if (dir != NULL) {
      char *cand = jyt_os_join(dir, tool);
      free(dir);
      if (cand != NULL) {
        char *resolved = jyt_os_resolve_exec_candidate(cand);
        free(cand);
        if (resolved != NULL) {
          return resolved;
        }
      }
    }
    if (delim == NULL) {
      break;
    }
    cursor = delim + 1;
  }
  return NULL;
}

static inline bool jyt_os_mtime_ns(const char *path, int64_t *sec_out, int64_t *nsec_out) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath == NULL) {
    return false;
  }
  WIN32_FILE_ATTRIBUTE_DATA data;
  BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &data);
  free(wpath);
  if (!ok) {
    return false;
  }
  uint64_t ticks = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32U) |
                   (uint64_t)data.ftLastWriteTime.dwLowDateTime;
  const uint64_t epoch_diff = 116444736000000000ULL;
  if (ticks < epoch_diff) {
    *sec_out = 0;
    *nsec_out = 0;
  } else {
    uint64_t unix_100ns = ticks - epoch_diff;
    *sec_out = (int64_t)(unix_100ns / 10000000ULL);
    *nsec_out = (int64_t)((unix_100ns % 10000000ULL) * 100ULL);
  }
  return true;
#else
  struct stat st;
  if (stat(path, &st) != 0) {
    return false;
  }
  *sec_out = (int64_t)st.st_mtime;
#if defined(__APPLE__)
  *nsec_out = (int64_t)st.st_mtimespec.tv_nsec;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
  *nsec_out = (int64_t)st.st_mtim.tv_nsec;
#else
  *nsec_out = 0;
#endif
  return true;
#endif
}

static inline bool jyt_os_is_newer(const char *input_path, const char *target_path) {
  int64_t in_sec = 0, in_nsec = 0;
  int64_t tg_sec = 0, tg_nsec = 0;
  if (!jyt_os_mtime_ns(input_path, &in_sec, &in_nsec)) {
    return false;
  }
  if (!jyt_os_mtime_ns(target_path, &tg_sec, &tg_nsec)) {
    return true;
  }
  if (in_sec != tg_sec) {
    return in_sec > tg_sec;
  }
  return in_nsec > tg_nsec;
}

static inline bool jyt_os_setenv(const char *name, const char *value) {
  if (name == NULL || value == NULL) {
    return false;
  }
#ifdef _WIN32
  return _putenv_s(name, value) == 0;
#else
  return setenv(name, value, 1) == 0;
#endif
}

static inline bool jyt_os_setenv_if_unset(const char *name, const char *value) {
  const char *cur = getenv(name);
  if (cur != NULL && cur[0] != '\0') {
    return true;
  }
  return jyt_os_setenv(name, value);
}

static inline bool jyt_os_mkdir_one(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
  if (jyt_os_is_dir(path)) {
    return true;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath == NULL) {
    return false;
  }
  BOOL ok = CreateDirectoryW(wpath, NULL);
  free(wpath);
  return ok || jyt_os_is_dir(path);
#else
  if (mkdir(path, 0755) == 0 || errno == EEXIST) {
    return jyt_os_is_dir(path);
  }
  return false;
#endif
}

static inline bool jyt_os_mkdir_p(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
  if (jyt_os_is_dir(path)) {
    return true;
  }
  char *copy = jyt_os_strdup(path);
  if (copy == NULL) {
    return false;
  }
  jyt_os_normalize_slashes(copy);
  size_t len = strlen(copy);
  while (len > 1U && copy[len - 1U] == '/') {
    copy[--len] = '\0';
  }
  size_t start = 1U;
#ifdef _WIN32
  if (len >= 3U && copy[1] == ':' && copy[2] == '/') {
    start = 3U;
  }
#endif
  for (size_t i = start; i < len; i++) {
    if (copy[i] == '/') {
      copy[i] = '\0';
      if (!jyt_os_mkdir_one(copy)) {
        free(copy);
        return false;
      }
      copy[i] = '/';
    }
  }
  bool ok = jyt_os_mkdir_one(copy);
  free(copy);
  return ok;
}

static inline long jyt_os_pid(void) {
#ifdef _WIN32
  return (long)GetCurrentProcessId();
#else
  return (long)getpid();
#endif
}

static inline char *jyt_os_select_writable_tmpdir(const char *root) {
  char *xdg_tmp = NULL;
  const char *xdg = getenv("XDG_CACHE_HOME");
  if (xdg != NULL && xdg[0] != '\0') {
    xdg_tmp = jyt_os_join(xdg, "tmp");
  } else if (root != NULL) {
    xdg_tmp = jyt_os_join(root, "build/cache/tmp");
  }
  char *build_tmp = root != NULL ? jyt_os_join(root, "build/tmp") : NULL;
#ifdef _WIN32
  char win_tmp[PATH_MAX];
  win_tmp[0] = '\0';
  JYT_WCHAR wtmp[PATH_MAX];
  DWORD wtlen = GetTempPathW(PATH_MAX, wtmp);
  if (wtlen > 0 && wtlen < PATH_MAX) {
    char *u = jyt_os_wide_to_utf8(wtmp);
    if (u != NULL) {
      size_t ulen = strlen(u);
      while (ulen > 1U && u[ulen - 1U] == '/') {
        u[--ulen] = '\0';
      }
      snprintf(win_tmp, sizeof(win_tmp), "%s", u);
      free(u);
    }
  }
  const char *cands[6] = {
    getenv("TMPDIR"),
    getenv("TEMP"),
    getenv("TMP"),
    win_tmp[0] != '\0' ? win_tmp : NULL,
    xdg_tmp,
    build_tmp
  };
  size_t cand_count = 6U;
#else
  const char *cands[5] = {
    getenv("TMPDIR"),
    "/private/tmp",
    "/tmp",
    xdg_tmp,
    build_tmp
  };
  size_t cand_count = 5U;
#endif
  static unsigned int probe_seq = 0;
  char *selected = NULL;
  for (size_t i = 0; i < cand_count; i++) {
    const char *cand = cands[i];
    if (cand == NULL || cand[0] == '\0') {
      continue;
    }
    if (!jyt_os_mkdir_p(cand)) {
      continue;
    }
    char probe_name[64];
    snprintf(probe_name, sizeof(probe_name), ".hey-drv-probe.%ld.%u", jyt_os_pid(), ++probe_seq);
    char *probe = jyt_os_join(cand, probe_name);
    if (probe == NULL) {
      continue;
    }
#ifdef _WIN32
    JYT_WCHAR *wprobe = jyt_os_utf8_to_wide(probe);
    bool ok = wprobe != NULL && CreateDirectoryW(wprobe, NULL);
    if (ok) {
      RemoveDirectoryW(wprobe);
    }
    free(wprobe);
#else
    bool ok = mkdir(probe, 0700) == 0;
    if (ok) {
      rmdir(probe);
    }
#endif
    free(probe);
    if (ok) {
      selected = jyt_os_strdup(cand);
      break;
    }
  }
  free(xdg_tmp);
  free(build_tmp);
  return selected;
}

static inline char *jyt_os_mkdtemp(const char *base_dir, const char *prefix) {
  if (base_dir == NULL || !jyt_os_mkdir_p(base_dir)) {
    return NULL;
  }
#ifdef _WIN32
  static unsigned int win_seq = 0;
  for (unsigned int attempt = 0; attempt < 256U; attempt++) {
    char leaf[128];
    snprintf(leaf, sizeof(leaf), "%s.%ld.%u", prefix != NULL ? prefix : "hey-work", jyt_os_pid(), ++win_seq);
    char *cand = jyt_os_join(base_dir, leaf);
    if (cand == NULL) {
      return NULL;
    }
    JYT_WCHAR *wcand = jyt_os_utf8_to_wide(cand);
    if (wcand != NULL && CreateDirectoryW(wcand, NULL)) {
      free(wcand);
      return cand;
    }
    free(wcand);
    free(cand);
  }
  return NULL;
#else
  size_t base_len = strlen(base_dir);
  const char *pfx = prefix != NULL ? prefix : "hey-work";
  size_t pfx_len = strlen(pfx);
  size_t cap = base_len + 1U + pfx_len + 8U;
  char *tmpl = (char *)malloc(cap);
  if (tmpl == NULL) {
    return NULL;
  }
  snprintf(tmpl, cap, "%s/%s.XXXXXX", base_dir, pfx);
  if (mkdtemp(tmpl) == NULL) {
    free(tmpl);
    return NULL;
  }
  return tmpl;
#endif
}

static inline void jyt_os_rm_rf(const char *path) {
  if (path == NULL || path[0] == '\0' || strcmp(path, "/") == 0) {
    return;
  }
#ifdef _WIN32
  JYT_WCHAR *wpath = jyt_os_utf8_to_wide(path);
  if (wpath == NULL) {
    return;
  }
  DWORD attrs = GetFileAttributesW(wpath);
  if (attrs == FILE_ATTRIBUTE_INVALID) {
    free(wpath);
    return;
  }
  if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    DeleteFileW(wpath);
    RemoveDirectoryW(wpath);
    free(wpath);
    return;
  }
  free(wpath);
  char *pattern = jyt_os_join(path, "*");
  if (pattern != NULL) {
    JYT_WCHAR *wpat = jyt_os_utf8_to_wide(pattern);
    free(pattern);
    if (wpat != NULL) {
      WIN32_FIND_DATAW fdata;
      HANDLE hfind = FindFirstFileW(wpat, &fdata);
      free(wpat);
      if (hfind != INVALID_HANDLE_VALUE) {
        do {
          char *entry_name = jyt_os_wide_to_utf8(fdata.cFileName);
          if (entry_name != NULL) {
            if (strcmp(entry_name, ".") != 0 && strcmp(entry_name, "..") != 0) {
              char *child = jyt_os_join(path, entry_name);
              if (child != NULL) {
                jyt_os_rm_rf(child);
                free(child);
              }
            }
            free(entry_name);
          }
        } while (FindNextFileW(hfind, &fdata));
        FindClose(hfind);
      }
    }
  }
  JYT_WCHAR *wdir = jyt_os_utf8_to_wide(path);
  if (wdir != NULL) {
    RemoveDirectoryW(wdir);
    free(wdir);
  }
#else
  struct stat st;
  if (lstat(path, &st) != 0) {
    return;
  }
  if (!S_ISDIR(st.st_mode)) {
    unlink(path);
    return;
  }
  DIR *dir = opendir(path);
  if (dir != NULL) {
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
      if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
        continue;
      }
      char *child = jyt_os_join(path, ent->d_name);
      if (child != NULL) {
        jyt_os_rm_rf(child);
        free(child);
      }
    }
    closedir(dir);
  }
  rmdir(path);
#endif
}

static inline bool jyt_os_rename_atomic(const char *src, const char *dst) {
#ifdef _WIN32
  JYT_WCHAR *wsrc = jyt_os_utf8_to_wide(src);
  JYT_WCHAR *wdst = jyt_os_utf8_to_wide(dst);
  if (wsrc == NULL || wdst == NULL) {
    free(wsrc);
    free(wdst);
    return false;
  }
  BOOL ok = MoveFileExW(wsrc, wdst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  free(wsrc);
  free(wdst);
  return ok != 0;
#else
  return rename(src, dst) == 0;
#endif
}

static inline void jyt_os_chmod_exec(const char *path) {
#ifdef _WIN32
  (void)path;
#else
  (void)chmod(path, 0755);
#endif
}

static inline char *jyt_os_read_file(const char *path, size_t *len_out) {
  if (len_out != NULL) {
    *len_out = 0;
  }
  if (path == NULL) {
    return NULL;
  }
  FILE *fp = fopen(path, "rb");
  if (fp == NULL) {
    return NULL;
  }
  size_t cap = 4096U;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (buf == NULL) {
    fclose(fp);
    return NULL;
  }
  for (;;) {
    if (len + 4096U + 1U > cap) {
      size_t next = cap * 2U;
      char *grown = (char *)realloc(buf, next);
      if (grown == NULL) {
        free(buf);
        fclose(fp);
        return NULL;
      }
      buf = grown;
      cap = next;
    }
    size_t got = fread(buf + len, 1U, 4096U, fp);
    len += got;
    if (got < 4096U) {
      break;
    }
  }
  fclose(fp);
  buf[len] = '\0';
  if (len_out != NULL) {
    *len_out = len;
  }
  return buf;
}

static inline bool jyt_os_write_file_atomic(const char *path, const void *data, size_t len, bool executable) {
  if (path == NULL) {
    return false;
  }
  char *dir = jyt_os_parent(path);
  if (dir == NULL || !jyt_os_mkdir_p(dir)) {
    free(dir);
    return false;
  }
  static unsigned int write_seq = 0;
  const char *base = jyt_os_basename(path);
  size_t tmp_cap = strlen(dir) + strlen(base) + 64U;
  char *tmp = (char *)malloc(tmp_cap);
  if (tmp == NULL) {
    free(dir);
    return false;
  }
  snprintf(tmp, tmp_cap, "%s/.%s.tmp.%ld.%u", dir, base, jyt_os_pid(), ++write_seq);
  free(dir);

  FILE *fp = fopen(tmp, "wb");
  if (fp == NULL) {
    free(tmp);
    return false;
  }
  bool ok = (len == 0) || (fwrite(data, 1U, len, fp) == len);
  if (fclose(fp) != 0) {
    ok = false;
  }
  if (!ok) {
    remove(tmp);
    free(tmp);
    return false;
  }
  if (executable) {
    jyt_os_chmod_exec(tmp);
  }
  if (!jyt_os_rename_atomic(tmp, path)) {
    remove(tmp);
    free(tmp);
    return false;
  }
  free(tmp);
  return true;
}

static inline bool jyt_os_copy_file(const char *src, const char *dst, bool executable) {
  size_t len = 0;
  char *bytes = jyt_os_read_file(src, &len);
  if (bytes == NULL) {
    return false;
  }
  bool ok = jyt_os_write_file_atomic(dst, bytes, len, executable);
  free(bytes);
  return ok;
}

#ifdef _WIN32
static inline bool jyt_os_win_append_wchar(JYT_WCHAR **buf, size_t *len, size_t *cap, JYT_WCHAR ch) {
  if (*len + 2U > *cap) {
    size_t next = *cap == 0 ? 128U : *cap * 2U;
    JYT_WCHAR *grown = (JYT_WCHAR *)realloc(*buf, next * sizeof(JYT_WCHAR));
    if (grown == NULL) {
      return false;
    }
    *buf = grown;
    *cap = next;
  }
  (*buf)[(*len)++] = ch;
  (*buf)[*len] = 0;
  return true;
}

static inline bool jyt_os_win_append_arg(JYT_WCHAR **cmd, size_t *len, size_t *cap, const char *arg_utf8, bool first) {
  JYT_WCHAR *warg = jyt_os_utf8_to_wide(arg_utf8);
  if (warg == NULL) {
    return false;
  }
  if (!first && !jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)' ')) {
    free(warg);
    return false;
  }
  bool need_quotes = warg[0] == 0;
  for (size_t i = 0; warg[i] != 0 && !need_quotes; i++) {
    if (warg[i] == (JYT_WCHAR)' ' || warg[i] == (JYT_WCHAR)'\t' || warg[i] == (JYT_WCHAR)'"') {
      need_quotes = true;
    }
  }
  if (!need_quotes) {
    for (size_t i = 0; warg[i] != 0; i++) {
      if (!jyt_os_win_append_wchar(cmd, len, cap, warg[i])) {
        free(warg);
        return false;
      }
    }
    free(warg);
    return true;
  }
  if (!jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'"')) {
    free(warg);
    return false;
  }
  size_t backslashes = 0;
  for (size_t i = 0; warg[i] != 0; i++) {
    if (warg[i] == (JYT_WCHAR)'\\') {
      backslashes++;
    } else if (warg[i] == (JYT_WCHAR)'"') {
      for (size_t b = 0; b < backslashes * 2U + 1U; b++) {
        if (!jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'\\')) {
          free(warg);
          return false;
        }
      }
      if (!jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'"')) {
        free(warg);
        return false;
      }
      backslashes = 0;
    } else {
      for (size_t b = 0; b < backslashes; b++) {
        if (!jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'\\')) {
          free(warg);
          return false;
        }
      }
      if (!jyt_os_win_append_wchar(cmd, len, cap, warg[i])) {
        free(warg);
        return false;
      }
      backslashes = 0;
    }
  }
  for (size_t b = 0; b < backslashes * 2U; b++) {
    if (!jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'\\')) {
      free(warg);
      return false;
    }
  }
  free(warg);
  return jyt_os_win_append_wchar(cmd, len, cap, (JYT_WCHAR)'"');
}

static inline JYT_WCHAR *jyt_os_win_build_cmdline(char *const *argv) {
  JYT_WCHAR *cmdline = NULL;
  size_t len = 0, cap = 0;
  for (size_t i = 0; argv[i] != NULL; i++) {
    if (!jyt_os_win_append_arg(&cmdline, &len, &cap, argv[i], i == 0)) {
      free(cmdline);
      return NULL;
    }
  }
  return cmdline;
}
#endif

static inline bool jyt_os_exec_replace(const char *prog, char *const *argv) {
  char *resolved = jyt_os_resolve_exec_candidate(prog);
  const char *actual = resolved != NULL ? resolved : prog;
#ifdef _WIN32
  JYT_WCHAR *wprog = jyt_os_utf8_to_wide(actual);
  JYT_WCHAR *cmdline = jyt_os_win_build_cmdline(argv);
  free(resolved);
  if (wprog == NULL || cmdline == NULL) {
    free(wprog);
    free(cmdline);
    return false;
  }
  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof(si));
  si.cb = (DWORD)sizeof(si);
  memset(&pi, 0, sizeof(pi));
  BOOL started = CreateProcessW(wprog, cmdline, NULL, NULL, 1, 0, NULL, NULL, &si, &pi);
  free(wprog);
  free(cmdline);
  if (!started) {
    return false;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exit_code = 70;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  ExitProcess((UINT)exit_code);
  return true;
#else
  execv(actual, argv);
  free(resolved);
  return false;
#endif
}

static inline bool jyt_os_run_process(
    const char *prog,
    char *const *argv,
    const char *stdout_path,
    const char *stderr_path,
    bool stdout_to_stderr,
    int *exit_code_out) {
  if (exit_code_out != NULL) {
    *exit_code_out = 127;
  }
  char *resolved = jyt_os_resolve_exec_candidate(prog);
  const char *actual = resolved != NULL ? resolved : prog;
#ifdef _WIN32
  JYT_WCHAR *wprog = jyt_os_utf8_to_wide(actual);
  JYT_WCHAR *cmdline = jyt_os_win_build_cmdline(argv);
  free(resolved);
  if (wprog == NULL || cmdline == NULL) {
    free(wprog);
    free(cmdline);
    return false;
  }
  SECURITY_ATTRIBUTES sa;
  memset(&sa, 0, sizeof(sa));
  sa.nLength = (DWORD)sizeof(sa);
  sa.bInheritHandle = 1;

  HANDLE h_out = INVALID_HANDLE_VALUE;
  HANDLE h_err = INVALID_HANDLE_VALUE;
  bool close_out = false;
  bool close_err = false;

  if (stderr_path != NULL) {
    JYT_WCHAR *werr = jyt_os_utf8_to_wide(stderr_path);
    if (werr == NULL) {
      free(wprog);
      free(cmdline);
      return false;
    }
    h_err = CreateFileW(werr, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(werr);
    if (h_err == INVALID_HANDLE_VALUE) {
      free(wprog);
      free(cmdline);
      return false;
    }
    close_err = true;
  } else {
    h_err = GetStdHandle(STD_ERROR_HANDLE);
  }

  if (stdout_to_stderr) {
    h_out = h_err;
  } else if (stdout_path != NULL) {
    JYT_WCHAR *wout = jyt_os_utf8_to_wide(stdout_path);
    if (wout == NULL) {
      if (close_err) CloseHandle(h_err);
      free(wprog);
      free(cmdline);
      return false;
    }
    h_out = CreateFileW(wout, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wout);
    if (h_out == INVALID_HANDLE_VALUE) {
      if (close_err) CloseHandle(h_err);
      free(wprog);
      free(cmdline);
      return false;
    }
    close_out = true;
  } else {
    h_out = GetStdHandle(STD_OUTPUT_HANDLE);
  }

  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof(si));
  si.cb = (DWORD)sizeof(si);
  if (stdout_path != NULL || stderr_path != NULL || stdout_to_stderr) {
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = h_out;
    si.hStdError = h_err;
  }
  memset(&pi, 0, sizeof(pi));
  BOOL started = CreateProcessW(wprog, cmdline, NULL, NULL, 1, 0, NULL, NULL, &si, &pi);
  free(wprog);
  free(cmdline);
  if (close_out) CloseHandle(h_out);
  if (close_err) CloseHandle(h_err);
  if (!started) {
    return false;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 70;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code_out != NULL) {
    *exit_code_out = (int)code;
  }
  return true;
#else
  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    free(resolved);
    return false;
  }
  if (pid == 0) {
    if (stderr_path != NULL) {
      int efd = open(stderr_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (efd < 0) {
        _exit(127);
      }
      if (dup2(efd, STDERR_FILENO) < 0) {
        _exit(127);
      }
      if (efd != STDERR_FILENO) {
        close(efd);
      }
    }
    if (stdout_to_stderr) {
      if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        _exit(127);
      }
    } else if (stdout_path != NULL) {
      int ofd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (ofd < 0) {
        _exit(127);
      }
      if (dup2(ofd, STDOUT_FILENO) < 0) {
        _exit(127);
      }
      if (ofd != STDOUT_FILENO) {
        close(ofd);
      }
    }
    execv(actual, argv);
    _exit(127);
  }
  free(resolved);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return false;
    }
  }
  if (exit_code_out != NULL) {
    if (WIFEXITED(status)) {
      *exit_code_out = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      *exit_code_out = 128 + WTERMSIG(status);
    } else {
      *exit_code_out = 70;
    }
  }
  return true;
#endif
}

static inline bool jyt_os_capture_stdout(
    const char *prog,
    char *const *argv,
    char **out_buf,
    size_t *out_len,
    int *exit_code_out) {
  if (out_buf != NULL) *out_buf = NULL;
  if (out_len != NULL) *out_len = 0;
  if (exit_code_out != NULL) *exit_code_out = 127;

  char *resolved = jyt_os_resolve_exec_candidate(prog);
  const char *actual = resolved != NULL ? resolved : prog;
#ifdef _WIN32
  JYT_WCHAR *wprog = jyt_os_utf8_to_wide(actual);
  JYT_WCHAR *cmdline = jyt_os_win_build_cmdline(argv);
  free(resolved);
  if (wprog == NULL || cmdline == NULL) {
    free(wprog);
    free(cmdline);
    return false;
  }
  SECURITY_ATTRIBUTES sa;
  memset(&sa, 0, sizeof(sa));
  sa.nLength = (DWORD)sizeof(sa);
  sa.bInheritHandle = 1;

  HANDLE read_pipe = INVALID_HANDLE_VALUE;
  HANDLE write_pipe = INVALID_HANDLE_VALUE;
  if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
    free(wprog);
    free(cmdline);
    return false;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

  JYT_WCHAR wnul[4] = { 'N', 'U', 'L', 0 };
  HANDLE h_nul = CreateFileW(wnul, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

  STARTUPINFOW si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof(si));
  si.cb = (DWORD)sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = write_pipe;
  si.hStdError = h_nul != INVALID_HANDLE_VALUE ? h_nul : GetStdHandle(STD_ERROR_HANDLE);
  memset(&pi, 0, sizeof(pi));

  BOOL started = CreateProcessW(wprog, cmdline, NULL, NULL, 1, 0, NULL, NULL, &si, &pi);
  free(wprog);
  free(cmdline);
  CloseHandle(write_pipe);
  if (h_nul != INVALID_HANDLE_VALUE) {
    CloseHandle(h_nul);
  }
  if (!started) {
    CloseHandle(read_pipe);
    return false;
  }
  size_t cap = 1024U, len = 0;
  char *buf = (char *)malloc(cap);
  if (buf != NULL) {
    for (;;) {
      if (len + 512U + 1U > cap) {
        size_t next = cap * 2U;
        char *grown = (char *)realloc(buf, next);
        if (grown == NULL) break;
        buf = grown;
        cap = next;
      }
      DWORD got = 0;
      if (!ReadFile(read_pipe, buf + len, 512U, &got, NULL) || got == 0) {
        break;
      }
      len += (size_t)got;
    }
    buf[len] = '\0';
  }
  CloseHandle(read_pipe);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 70;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (exit_code_out != NULL) *exit_code_out = (int)code;
  if (out_buf != NULL) *out_buf = buf;
  else free(buf);
  if (out_len != NULL) *out_len = len;
  return true;
#else
  int pipefd[2];
  if (pipe(pipefd) != 0) {
    free(resolved);
    return false;
  }
  fflush(stdout);
  fflush(stderr);
  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    free(resolved);
    return false;
  }
  if (pid == 0) {
    close(pipefd[0]);
    if (dup2(pipefd[1], STDOUT_FILENO) < 0) {
      _exit(127);
    }
    if (pipefd[1] != STDOUT_FILENO) {
      close(pipefd[1]);
    }
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
      (void)dup2(devnull, STDERR_FILENO);
      if (devnull != STDERR_FILENO) close(devnull);
    }
    execv(actual, argv);
    _exit(127);
  }
  free(resolved);
  close(pipefd[1]);

  size_t cap = 1024U, len = 0;
  char *buf = (char *)malloc(cap);
  if (buf != NULL) {
    for (;;) {
      if (len + 512U + 1U > cap) {
        size_t next = cap * 2U;
        char *grown = (char *)realloc(buf, next);
        if (grown == NULL) break;
        buf = grown;
        cap = next;
      }
      ssize_t got = read(pipefd[0], buf + len, 512U);
      if (got < 0) {
        if (errno == EINTR) continue;
        break;
      }
      if (got == 0) break;
      len += (size_t)got;
    }
    buf[len] = '\0';
  }
  close(pipefd[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) break;
  }
  if (exit_code_out != NULL) {
    if (WIFEXITED(status)) {
      *exit_code_out = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      *exit_code_out = 128 + WTERMSIG(status);
    } else {
      *exit_code_out = 70;
    }
  }
  if (out_buf != NULL) *out_buf = buf;
  else free(buf);
  if (out_len != NULL) *out_len = len;
  return true;
#endif
}

#endif /* JYT_DRIVER_PLATFORM_H */
