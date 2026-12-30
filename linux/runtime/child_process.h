#ifndef PAPER_CHILD_PROCESS_H
#define PAPER_CHILD_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *data;
    size_t length, capacity;
} PaperChildOutput;

typedef struct {
    char **argv;
    size_t argc;
    bool shell;
    PaperChildOutput out, err;
    int32_t status, signal;
    char error[512];
} PaperChildJob;

typedef struct PaperChildProcess PaperChildProcess;

typedef struct {
    PaperChildProcess *process;
    intptr_t input, output, error;
} PaperChildStreams;

PaperChildStreams paper_child_launch(PaperChildJob *job);
void paper_child_retain(PaperChildProcess *process);
void paper_child_release(PaperChildProcess *process);
bool paper_child_poll(PaperChildProcess *process, int32_t *status);
void paper_child_wait_tick(void);

void paper_child_run(void *job);
void paper_child_free(void *job);

#endif
