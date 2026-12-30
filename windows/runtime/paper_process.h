#ifndef PAPER_PROCESS_H
#define PAPER_PROCESS_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <wchar.h>
typedef wchar_t PaperProcessArg;
#define P_PROCESS_MAIN int wmain(int argc, wchar_t **argv)
#else
typedef char PaperProcessArg;
void paper_process_environment_lock(void);
void paper_process_environment_unlock(void);
#define P_PROCESS_MAIN int main(int argc, char **argv)
#endif

void paper_process_init(int argc, PaperProcessArg **argv);
size_t paper_process_arg_count(void);
char *paper_process_arg(size_t index, const char *at);
char *paper_process_cwd(const char *at);
void paper_process_chdir(const char *directory, const char *at);
char *paper_process_getenv(const char *name, const char *at);
void paper_process_setenv(const char *name, const char *value, const char *at);
int32_t paper_process_system(const char *command, const char *at);
_Noreturn void paper_process_exit(int32_t code);

#endif
