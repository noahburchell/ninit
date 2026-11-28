#include "drain.h"
#include "cgroup.h"
#include "fail.h"
#include "logging.h"
#include "ngraph.h"
#include "ninit.h"
#include "pidmap.h"
#include "reap.h"
#include "state.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

void close_fds(uint32_t i) {
	struct run* r = &runs[i];

	if(r->out_fd >= 0) {
		close(r->out_fd);
		r->out_fd = -1;
	}

	if(r->ntf_fd >= 0) {
		close(r->ntf_fd);
		r->ntf_fd = -1;
	}
}

void maybe_free(uint32_t i) {
	struct run* r = &runs[i];

	if(r->pid == 0 && !r->stale_pid && r->out_fd < 0 && r->ntf_fd < 0
	   && !r->restart_at && r->op == SVC_OP_NONE && live_has(i)) {
		cgroup_drop(i);
		live_del(i);
	}
}

static void flush_line(uint32_t i) {
	struct run* r = &runs[i];

	if(r->line_len) {
		log_note("%s: %.*s", ng_name(map, i), (int)r->line_len, outs[i].line);
	}

	r->line_len = 0;
}

static void absorb(uint32_t i, const char* buf, size_t len) {
	struct run* r = &runs[i];
	struct run_out* o = &outs[i];

	if(len >= TAIL_CAP) {
		memcpy(o->tail, buf + len - TAIL_CAP, TAIL_CAP);
		r->tail_len = TAIL_CAP;
	} else {
		if(r->tail_len + len > TAIL_CAP) {
			size_t keep = TAIL_CAP - len;

			memmove(o->tail, o->tail + r->tail_len - keep, keep);
			r->tail_len = (uint16_t)keep;
		}

		memcpy(o->tail + r->tail_len, buf, len);
		r->tail_len += (uint16_t)len;
	}

	for(size_t k = 0; k < len;) {
		const char* nl = memchr(buf + k, '\n', len - k);
		size_t seg = (nl ? (size_t)(nl - buf) : len) - k;

		while(seg) {
			size_t take = LINE_CAP - r->line_len;

			if(!take) {
				flush_line(i);
				take = LINE_CAP;
			}

			if(take > seg) {
				take = seg;
			}

			memcpy(o->line + r->line_len, buf + k, take);
			r->line_len += (uint16_t)take;
			k += take;
			seg -= take;
		}

		if(nl) {
			flush_line(i);
			k++;
		}
	}
}

void drain_out(uint32_t i, uint8_t chunks, bool budgeted) {
	struct run* r = &runs[i];
	char buf[4096];

	while(r->out_fd >= 0 && chunks--) {
		size_t take = sizeof(buf);
		ssize_t k;

		if(budgeted) {
			if(!drain_left) {
				drain_rotor = i;
				return;
			}

			if(drain_left < take) {
				take = drain_left;
			}
		}

		k = read(r->out_fd, buf, take);

		if(k > 0) {
			if(budgeted) {
				drain_left -= (uint32_t)k;
			}

			absorb(i, buf, (size_t)k);
			continue;
		}

		if(k < 0 && errno == EINTR) {
			continue;
		}

		if(k < 0 && errno == EAGAIN) {
			return;
		}

		close(r->out_fd);
		r->out_fd = -1;
		flush_line(i);
	}
}

void drain_notify(uint32_t i, uint8_t chunks) {
	struct run* r = &runs[i];
	char buf[256];

	while(r->ntf_fd >= 0 && chunks--) {
		ssize_t k = read(r->ntf_fd, buf, sizeof(buf));

		if(k > 0) {
			if(r->starting && !r->hup && memchr(buf, '\n', (size_t)k)) {
				int64_t ms = now_ms() - r->started;

				r->starting = 0;
				log_done("%s (%" PRId64 " ms)", ng_name(map, i), ms);
				if(state[i] == NG_ST_RUNNING || state[i] == NG_ST_DONE) {
					complete(i);
				}
			}

			continue;
		}

		if(k < 0 && errno == EINTR) {
			continue;
		}

		if(k < 0 && errno == EAGAIN) {
			return;
		}

		close(r->ntf_fd);
		r->ntf_fd = -1;
		if(!r->starting) {
			maybe_free(i);
			return;
		}

		if(r->pid > 0) {
			// a service that is being stopped closes it on its way out and keeps its stop-timeout
			if(!want[i]) {
				r->hup = 1;
				signal_group(i, SIGKILL);
			}

			return;
		}

		start_failed(i, FAIL_ST_NOTIFY_HUP);
		return;
	}
}

void drain_exec(uint32_t i) {
	struct run* r = &runs[i];
	char buf[8];

	while(r->ntf_fd >= 0) {
		ssize_t k = read(r->ntf_fd, buf, sizeof(buf));

		if(k < 0 && errno == EINTR) {
			continue;
		}

		if(k < 0 && errno == EAGAIN) {
			return;
		}

		close(r->ntf_fd);
		r->ntf_fd = -1;
		// SIGTERM ends a child that has not reached execve, and its pipe closes all the same
		if(k > 0 || !r->starting || want[i]) {
			return;
		}

		r->starting = 0;
		log_done("%s (%" PRId64 " ms)", ng_name(map, i), now_ms() - r->started);
		if(state[i] == NG_ST_RUNNING || state[i] == NG_ST_DONE) {
			complete(i);
		}
	}
}

void drain_output(void) {
	uint32_t k = n_live;

	while(k--) {
		uint32_t i = live[k];

		if(runs[i].out_fd >= 0) {
			drain_out(i, DRAIN_POLL_CHUNKS, true);
		}
	}
}

void drain_all(void) {
	uint32_t k;

	for(k = 0; k < n_live;) {
		uint32_t i = live[k];

		if(runs[i].out_fd >= 0) {
			drain_out(i, DRAIN_POLL_CHUNKS, true);
		}

		if(runs[i].ntf_fd >= 0) {
			if(runs[i].ntf_exec) {
				drain_exec(i);
			} else {
				drain_notify(i, DRAIN_POLL_CHUNKS);
			}
		}

		if(live_has(i)) {
			maybe_free(i);
		}

		// dropping a service swaps another one into this slot
		if(k < n_live && live[k] == i) {
			k++;
		}
	}
}
