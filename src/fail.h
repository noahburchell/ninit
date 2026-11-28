#pragma once

#include "../help/str.h"

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#define NG_ST_PENDING 0
#define NG_ST_RUNNING 1

#define NG_ST_DONE    2
#define NG_ST_FAILED  3
#define NG_ST_SKIPPED 4

struct run;

enum fail_act {
	FAIL_RETRY,
	FAIL_WARN,
	FAIL_STOP,
	FAIL_SHELL,
};

#define FAIL_ST_NOTIFY_HUP (-1)
#define FAIL_ST_TIMEOUT	   (-2)

void fail_describe(int status, char* buf, size_t cap);

enum fail_act fail_service(const void* map, uint32_t i, int status, uint8_t attempt,
			   uint8_t tries, str tail);

// state, up and released are byte arrays, which may alias anything, restrict says they do not
uint32_t fail_poison(const void* map, uint32_t i, uint8_t* restrict state, const uint8_t* restrict up,
		     const uint8_t* restrict released, const struct run* rs, uint32_t* restrict undone,
		     uint32_t* restrict waiting);

uint32_t fail_poison_deps(const void* map, uint32_t i, uint8_t* restrict state, const uint8_t* restrict up,
			  const uint8_t* restrict released, const struct run* rs, uint32_t* restrict undone,
			  uint32_t* restrict waiting);

void ninit_cloexec_except(int keep);
void console_front(bool text);

void ninit_oom_score_adj(str v);

void fail_emergency_shell(const char* why);

bool fail_emergency_reaped(pid_t pid, int status);

int64_t fail_emergency_due(void);

void fail_emergency_tick(void);

int fail_emergency_fd(void);

void fail_emergency_report(void);

void fail_summary(const void* map, const uint8_t* state);
