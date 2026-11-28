#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sim.h"

static void test_put(void) {
	char b[64];
	size_t n;

	n = put_num(b, 0, 0);
	is_int(n, 1, "put_num 0 is one digit");
	b[n] = '\0';
	is_str(b, "0", "put_num 0");
	n = put_num(b, 0, 4294967295u);
	b[n] = '\0';
	is_str(b, "4294967295", "put_num of the largest unsigned");
	n = put_str(b, 0, "errno ");
	n = put_num(b, n, 13);
	b[n] = '\0';
	is_str(b, "errno 13", "put_str then put_num");
}

static void test_unescape(void) {
	static const struct {
		const char* in;
		const char* out;
	} v[] = {
		{ "/mnt/a\\040b", "/mnt/a b" },
		{ "/x\\011y", "/x\ty" },
		{ "/back\\134slash", "/back\\slash" },
		{ "/nl\\012", "/nl\n" },
		{ "/two\\040\\040", "/two  " },
		{ "/bad\\8", "/bad\\8" },
		{ "/short\\04", "/short\\04" },
		{ "/end\\", "/end\\" },
		{ "/plain", "/plain" },
		{ "", "" },
	};

	for(size_t k = 0; k < sizeof(v) / sizeof(*v); k++) {
		char buf[64], what[96];

		snprintf(buf, sizeof(buf), "%s", v[k].in);
		unescape_mount(buf);
		snprintf(what, sizeof(what), "unescape_mount case %zu", k);
		is_str(buf, v[k].out, what);
	}
}

static void test_rtc_local(void) {
	static const struct {
		const char* text;
		int local;
	} v[] = {
		{ "0.0 0 0.0\n0\nLOCAL\n", 1 },
		{ "0.0 0 0.0\n0\nLOCAL", 1 },
		{ "0.0 0 0.0\n0\nUTC\n", 0 },
		{ "0.0 0 0.0\n0\nLOCALTIME\n", 0 },
		{ "0.0 0 0.0\n0\nlocal\n", 0 },
		{ "0.0 0 0.0\nLOCAL\n", 0 },
		{ "LOCAL\n", 0 },
		{ "", 0 },
	};
	char path[] = "/tmp/ninit-t-ninit-adjtime.XXXXXX";
	int fd = mkstemp(path);

	close(fd);
	adjtime_path = path;
	for(size_t k = 0; k < sizeof(v) / sizeof(*v); k++) {
		fd = open(path, O_WRONLY | O_TRUNC);
		(void)!write(fd, v[k].text, strlen(v[k].text));
		close(fd);
		ok(rtc_local() == v[k].local, "adjtime case %zu is %s", k, v[k].local ? "LOCAL" : "UTC");
	}

	unlink(path);
	adjtime_path = NULL;
	ok(rtc_local() == 0, "without /etc/adjtime the clock is UTC");
}

// random insertions and deletions against a plain array model
static void test_pid_table(void) {
	pid_t model[64];
	uint32_t mval[64];
	int nm = 0, bad = 0, it;

	pid_mask = 63;
	pid_key = calloc(64, sizeof(*pid_key));
	pid_val = calloc(64, sizeof(*pid_val));
	runs = calloc(64, sizeof(*runs));
	n_live = 0;

	for(it = 0; it < 200000 && !bad; it++) {
		if(nm < 40 && (nm == 0 || tap_below(3))) {
			// pids that collide in the low bits stress the probing
			pid_t p = (pid_t)(1 + tap_below(4) * 64 + tap_below(8) * 4096 + tap_below(200));
			int dup = 0;

			for(int k = 0; k < nm; k++) {
				dup |= model[k] == p;
			}

			if(dup) {
				continue;
			}

			model[nm] = p;
			mval[nm] = tap_below(64);
			runs[mval[nm]].pid = p;
			pid_put(p, mval[nm]);
			nm++;
		} else {
			int k = (int)tap_below((uint32_t)nm);

			pid_del(model[k]);
			model[k] = model[--nm];
			mval[k] = mval[nm];
		}

		for(int k = 0; k < nm; k++) {
			bool stale;
			uint32_t got;

			runs[mval[k]].pid = model[k];
			got = find_pid(model[k], &stale);
			if(got != mval[k]) {
				tap_diag("iteration %d: pid %d maps to %u, want %u", it, (int)model[k], got,
					 mval[k]);
				bad = 1;
				break;
			}
		}

		{
			bool stale;
			pid_t absent = (pid_t)(900000 + tap_below(1000));

			if(find_pid(absent, &stale) != UINT32_MAX) {
				tap_diag("iteration %d: absent pid %d found", it, (int)absent);
				bad = 1;
			}
		}
	}

	ok(!bad, "the pid table agrees with a model over 200000 random operations");
	{
		uint32_t used = 0;

		for(uint32_t k = 0; k <= pid_mask; k++) {
			used += pid_key[k] != 0;
		}

		is_int(used, nm, "the table holds exactly the live entries");
	}

	free(pid_key);
	free(pid_val);
	free(runs);
	pid_key = NULL;
	pid_val = NULL;
	runs = NULL;
}

static void test_sim_basic(void) {
	static const struct gb_svc sv[] = {
		GB_ONESHOT("a", "x"),
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x" },
		GB_ONESHOT("b", "x"),
		GB_TARGET("t"),
		GB_ONESHOT("late", "x"),
	};
	static const struct gb_edge e[] = { { 0, 2 }, { 1, 3 }, { 2, 3 }, { 3, 4 } };

	sim_load(sv, 5, e, 4);
	ok(inv_ok("after start_graph"), "boot starts with consistent counters");
	is_str(st_of("a"), "starting", "a root oneshot is starting");
	is_str(st_of("d"), "starting", "a root daemon is starting");
	is_str(st_of("b"), "pending", "a dependent is pending");
	sim_ready(svc_by("a"));
	is_str(st_of("a"), "up", "a oneshot that exits 0 is up");
	is_str(st_of("b"), "starting", "its dependent starts at once");
	sim_ready(svc_by("b"));
	is_str(st_of("t"), "pending", "a target waits for every prerequisite");
	sim_say(svc_by("d"), "part");
	is_str(st_of("d"), "starting", "notify bytes without a newline are not readiness");
	sim_ready(svc_by("d"));
	is_str(st_of("t"), "up", "a target is up once its prerequisites are");
	is_str(st_of("late"), "starting", "and releases its dependents");
	sim_ready(svc_by("late"));
	sim_advance(10);
	ok(boot_ms >= 0, "the boot summary is printed once nothing is starting");
	ok(inv_ok("after boot"), "the counters agree after boot");
	is_int(n_up, 5, "all five services are up");
}

static void test_sim_restart_backoff(void) {
	static const struct gb_svc sv[] = {
		{ .name = "r", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .restart = 1, .notify = 3, .script = "x", .pol = { .start_ms = 300 } },
	};
	static const struct gb_svc slow[] = {
		{ .name = "slow", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .restart = 1, .notify = 3, .script = "x", .pol = { .start_ms = 12000 } },
	};
	long long expect[] = { 100, 250, 500, 1000, 2000, 5000, 5000 };
	uint32_t i;
	int bad = 0;

	sim_load(sv, 1, NULL, 0);
	i = svc_by("r");
	sim_ready(i);
	for(size_t k = 0; k < sizeof(expect) / sizeof(*expect); k++) {
		long long t0;

		sim_exit_svc(i, 1 << 8);
		t0 = fake_ms;
		if(runs[i].restart_at - t0 != expect[k] && bad++ < 3) {
			tap_diag("exit %zu: restart in %lld ms, want %lld", k, runs[i].restart_at - t0, expect[k]);
		}

		sim_advance(expect[k] + 50);
		sim_ready(i);
	}

	ok(!bad, "restart delays run 100, 250, 500, 1000, 2000, 5000, 5000 ms");
	sim_advance(10000);
	sim_exit_svc(i, 1 << 8);
	is_int(runs[i].restart_at - fake_ms, 100, "10 s up resets the delay to 100 ms");
	ok(inv_ok("restart"), "the counters agree through restarts");

	// a respawn that never becomes ready is killed at its start-timeout, then waits 250 ms
	sim_advance(150);
	is_str(st_of("r"), "down", "a respawning daemon is down until ready");
	{
		int forks = n_kids;
		long long t_kill = 0, t_spawn = 0;

		for(int k = 0; k < 200 && !t_spawn; k++) {
			fake_ms += 5;
			sim_step();
			if(!t_kill && runs[i].pid <= 0) {
				t_kill = fake_ms;
			}

			if(t_kill && n_kids > forks + 0 && runs[i].pid > 0) {
				t_spawn = fake_ms;
			}
		}

		ok(t_kill && t_spawn && t_spawn - t_kill >= 250,
		   "a respawn killed at its timeout waits its 250 ms backoff (respawned after %lld ms)",
		   t_spawn - t_kill);
	}

	ok(inv_ok("timeout respawn"), "the counters agree after timed out respawns");

	// a respawn that cannot fork has no process to wait on
	sim_load(sv, 1, NULL, 0);
	i = svc_by("r");
	sim_ready(i);
	sim_exit_svc(i, 1 << 8);
	sim_fork_fail = 1;
	sim_advance(150);
	sim_fork_fail = 0;
	ok(runs[i].pid <= 0 && runs[i].restart_at, "a respawn that cannot fork is scheduled again");
	ok(!runs[i].starting, "and is not starting without a process");
	sim_advance(300);
	sim_ready(i);
	is_str(st_of("r"), "up", "it comes up once fork works again");
	ok(inv_ok("fork respawn"), "the counters agree after a failed respawn");

	// a respawn that is never ready was never up, 12 s of starting does not reset the delay
	sim_load(slow, 1, NULL, 0);
	i = svc_by("slow");
	sim_ready(i);
	sim_exit_svc(i, 1 << 8);
	sim_advance(150);
	logcap_begin();
	for(int k = 0; k < 400 && !runs[i].restart_at; k++) {
		sim_advance(50);
	}

	is_int(runs[i].restart_at - fake_ms, 250, "a respawn killed at its start-timeout of 12 s keeps its delay");
	ok(logcap_count("slow: exited (timed out and was killed) after ") == 1
		   && logcap_count("ms, before it became ready, restarting in 250 ms") == 1 && !logcap_count("ms up"),
	   "and is not reported as up");
}

static void test_sim_ctl(void) {
	static const struct gb_svc sv[] = {
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .script = "x", .pol = { .stop_ms = 200 } },
		GB_ONESHOT("o", "x"),
		GB_TARGET("t"),
	};
	static const struct gb_edge e[] = { { 0, 2 } };
	const char* r;
	uint32_t d;

	sim_load(sv, 3, e, 1);
	d = svc_by("d");
	sim_ready(d);
	sim_ready(svc_by("o"));
	r = sim_ctl("status");
	has_str(r, ". d up wanted pid ", "status lists d");
	has_str(r, "+ 3 services, 3 up\n", "status ends with the count");
	r = sim_ctl("stop d");
	is_str(r, "+ d stopped\n", "stop of a daemon that exits on SIGTERM");
	is_str(st_of("d"), "down", "it is down");
	is_str(st_of("t"), "down", "and so is the target over it");
	r = sim_ctl("stop d");
	is_str(r, "+ d already stopped\n", "stopping it again");
	r = sim_ctl("start d");
	is_str(r, "+ d up\n", "start brings it back once its shell execs");
	{
		struct sim_child* c = kid_svc(d);

		if(c) {
			c->ignore_term = 1;
		}

		ok(c != NULL, "the restarted daemon has a process");
	}

	r = sim_ctl("stop d");
	is_str(r, "+ d stopped after SIGKILL\n", "a daemon ignoring SIGTERM is killed after stop-timeout");
	r = sim_ctl("start t");
	is_str(r, "- t is a target, it has no process\n", "a target cannot be started");
	r = sim_ctl("start zz");
	is_str(r, "- no service named zz\n", "an unknown name is refused");
	r = sim_ctl("frob");
	is_str(r, "- unknown command 'frob'\n", "an unknown verb is refused");
	r = sim_ctl("resume");
	is_str(r, "+ nothing to resume\n", "resume with nothing failed");
	ok(inv_ok("ctl"), "the counters agree after control operations");
}

// a refused start must not leave a service counted up while it is listed pending
static void test_sim_refused(void) {
	static const struct gb_svc sv[] = {
		{ .name = "p", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .script = "x" },
		GB_ONESHOT("o", "x"),
		GB_TARGET("t"),
	};
	static const struct gb_edge e[] = { { 0, 1 }, { 1, 2 } };
	const char* r;

	sim_load(sv, 3, e, 2);
	sim_step();
	sim_ready(svc_by("o"));
	is_str(st_of("o"), "up", "o is up");
	is_str(st_of("t"), "up", "t is up");
	sim_ctl("stop p");
	r = sim_ctl("start o");
	is_str(r, "- o waiting on a prerequisite\n", "start of o is refused while p is stopped");
	is_str(st_of("o"), "pending", "o is left pending");
	r = sim_ctl("status");
	{
		uint32_t rows = 0;
		const char* p = r;
		char expect[64];

		while((p = strstr(p, " up ")) != NULL) {
			rows++;
			p++;
		}

		snprintf(expect, sizeof(expect), "+ 3 services, %u up\n", rows);
		has_str(r, expect, "the up count matches the services listed up");
	}

	is_str(st_of("t"), "down", "a target over a pending prerequisite is down");
}

// a start between attempts cannot go on once its prerequisite is gone for good
static void test_sim_retry_prereq(void) {
	static const struct gb_svc sv[] = {
		{ .name = "a", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x" },
		{ .name = "b", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .start_tries = 3, .retry_ms = 500 } },
	};
	static const struct gb_edge e[] = { { 0, 1 } };
	uint32_t a, b;

	sim_load(sv, 2, e, 1);
	a = svc_by("a");
	b = svc_by("b");
	sim_ready(a);
	sim_exit_svc(b, 1 << 8);
	is_str(st_of("b"), "starting", "b failed once and waits to retry");
	logcap_begin();
	sim_exit_svc(a, 1 << 8);
	is_str(st_of("b"), "skipped", "b is skipped once a is gone for good");
	has_str(logcap_text(), "WARN > a: 1 dependent service will not start\n", "and counted against a");
	is_int(runs[b].restart_at, 0, "its retry is off");
	sim_advance(3000);
	ok(boot_ms >= 0, "the boot is done");
	ok(inv_ok("retry prereq"), "the counters agree");
}

// a stop between start attempts ends the start, nothing is left starting without a process
static void test_sim_stop_in_backoff(void) {
	static const struct gb_svc sv[] = {
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .start_tries = 3, .retry_ms = 500 } },
	};
	const char* r;
	uint32_t d;

	sim_load(sv, 1, NULL, 0);
	d = svc_by("d");
	sim_exit_svc(d, 1 << 8);
	is_str(st_of("d"), "starting", "d failed once and waits to retry");
	r = sim_ctl("stop d");
	is_str(r, "+ d already stopped\n", "a stop between attempts finds no process");
	is_str(st_of("d"), "pending", "and leaves d pending");
	is_int(runs[d].restart_at, 0, "its retry is off");
	sim_advance(3000);
	ok(boot_ms >= 0, "the boot is done");
	ok(inv_ok("stop in backoff"), "the counters agree");
	r = sim_ctl("status d");
	has_str(r, ". d pending stopped pid 0\n", "status shows it held stopped");
}

// a deps:order target keeps its dependents and is itself down while its prerequisite is
static void test_sim_order_target(void) {
	static const struct gb_svc sv[] = {
		GB_DAEMON("a", "x"),
		{ .name = "t", .type = NG_TYPE_TARGET, .onfail = GB_DEFAULT, .pol = { .pflags = NG_PF_ORDER_ONLY } },
		GB_ONESHOT("o", "x"),
	};
	static const struct gb_edge e[] = { { 0, 1 }, { 1, 2 } };
	const char* r;

	sim_load(sv, 3, e, 2);
	sim_ready(svc_by("a"));
	sim_ready(svc_by("o"));
	is_str(st_of("t"), "up", "an order target is up once its prerequisite is");
	is_str(st_of("o"), "up", "and so is its dependent");
	r = sim_ctl("stop a");
	is_str(r, "+ a stopped\n", "the prerequisite stops");
	is_str(st_of("t"), "down", "the target is down with it");
	is_str(st_of("o"), "up", "its dependent stays up");
	has_str(sim_ctl("status"), "+ 3 services, 1 up\n", "the count follows");
	r = sim_ctl("start a");
	is_str(r, "+ a up\n", "the prerequisite starts again");
	is_str(st_of("t"), "up", "and the target is up again");
	ok(inv_ok("order target"), "the counters agree");
}

// a deps:order target that was skipped comes back with its prerequisite, before or after a resume
static void test_sim_order_target_skipped(void) {
	static const struct gb_svc sv[] = {
		GB_DAEMON("a", "x"),
		{ .name = "t", .type = NG_TYPE_TARGET, .onfail = GB_DEFAULT, .pol = { .pflags = NG_PF_ORDER_ONLY } },
		GB_ONESHOT("o", "x"),
	};
	static const struct gb_edge e[] = { { 0, 1 }, { 1, 2 } };

	for(int resume = 0; resume < 2; resume++) {
		sim_load(sv, 3, e, 2);
		sim_ready(svc_by("a"));
		sim_ready(svc_by("o"));
		sim_exit_svc(svc_by("a"), 1 << 8);
		is_str(st_of("t"), "skipped", "an order target is skipped once its prerequisite is gone for good");
		if(resume) {
			has_str(sim_ctl("resume"), "+ resuming 1 service, 0 started\n", "resume returns it to pending");
			is_str(st_of("t"), "pending", "where it waits for its prerequisite");
		}

		is_str(sim_ctl("start a"), "+ a up\n", "the prerequisite starts again");
		is_str(st_of("t"), "up", resume ? "and the resumed target is up" : "and the skipped target is up");
		ok(inv_ok("order target skipped"), "the counters agree");
	}
}

// a process SIGKILL has not ended yet keeps a resumed service pending, its exit starts the service
static void test_sim_resume_stale(void) {
	static const struct gb_svc sv[] = {
		{ .name = "x", .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x", .pol = { .start_ms = 100 } },
	};
	uint32_t x;

	sim_load(sv, 1, NULL, 0);
	x = svc_by("x");
	kid_main(x)->stubborn = 1;
	sim_advance(200);
	is_str(st_of("x"), "failed", "a start that timed out has failed");
	ok(runs[x].stale_pid != 0, "its process has not exited");
	has_str(sim_ctl("resume"), "+ resuming 1 service, 0 started\n", "resume cannot start it yet");
	is_str(st_of("x"), "pending", "it is pending");
	kids_finish();
	sim_step();
	is_str(st_of("x"), "starting", "and starts once the process has exited");
	ok(inv_ok("resume stale"), "the counters agree");
}

// a stop ends the start it interrupts, the start-timeout does not turn it into a failure
static void test_sim_stop_start_timeout(void) {
	static const struct gb_svc sv[] = {
		{ .name = "x", .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x", .pol = { .start_ms = 600, .stop_ms = 400 } },
		GB_ONESHOT("y", "x"),
	};
	static const struct gb_edge e[] = { { 0, 1 } };

	sim_load(sv, 2, e, 1);
	kid_main(svc_by("x"))->ignore_term = 1;
	sim_advance(400);
	logcap_begin();
	is_str(sim_ctl("stop x"), "+ x stopped after SIGKILL\n", "a stop that outlasts the start-timeout runs its stop-timeout");
	is_str(st_of("x"), "pending", "the service is pending, not failed");
	is_str(st_of("y"), "pending", "and its dependent is not skipped");
	ok(!strstr(logcap_text(), "timed out"), "no start timeout is logged");
	ok(inv_ok("stop during start"), "the counters agree");
}

// SIGTERM ends a child before its execve, the exec pipe closing then is not readiness
static void test_sim_stop_before_exec(void) {
	static const struct gb_svc sv[] = {
		GB_DAEMON("d", "x"),
		GB_ONESHOT("o", "x"),
	};
	static const struct gb_edge e[] = { { 0, 1 } };

	sim_load(sv, 2, e, 1);
	logcap_begin();
	is_str(sim_ctl("stop d"), "+ d stopped\n", "a daemon is stopped before its shell execs");
	is_str(st_of("d"), "pending", "it is pending");
	is_str(st_of("o"), "pending", "and its dependent was never started");
	ok(!strstr(logcap_text(), "DONE > d"), "the daemon is not logged as ready");
	ok(inv_ok("stop before exec"), "the counters agree");
}

// a daemon that closes its notify fd while it is being stopped keeps its stop-timeout
static void test_sim_stop_closes_notify(void) {
	static const struct gb_svc sv[] = {
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .stop_ms = 400 } },
	};
	struct sim_child* c;

	sim_load(sv, 1, NULL, 0);
	c = kid_main(svc_by("d"));
	c->ignore_term = 1;
	close(c->ntf_w);
	c->ntf_w = -1;
	is_str(sim_ctl("stop d"), "+ d stopped after SIGKILL\n", "SIGKILL waits for the stop-timeout");
	is_str(st_of("d"), "pending", "the daemon is pending");
	ok(inv_ok("stop closes notify"), "the counters agree");
}

// a oneshot that is run again stays up until a failed prerequisite skips it
static void test_sim_skip_rerun(void) {
	static const struct gb_svc sv[] = {
		{ .name = "a", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .start_ms = 100, .start_tries = 1 } },
		{ .name = "o", .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x", .pol = { .start_tries = 2, .retry_ms = 60000 } },
	};
	static const struct gb_edge e[] = { { 0, 1 } };
	uint32_t o;

	sim_load(sv, 2, e, 1);
	o = svc_by("o");
	sim_ready(svc_by("a"));
	sim_ready(o);
	sim_ctl("start o");
	is_str(st_of("o"), "starting", "a completed oneshot is run again");
	ok(up[o], "and stays up for its dependents meanwhile");
	sim_exit_svc(o, 1 << 8);
	ok(runs[o].restart_at != 0, "its first attempt fails and a retry is pending");
	is_str(sim_ctl("stop a"), "+ a stopped\n", "its prerequisite stops");
	is_str(sim_ctl("start a"), "- a failed\n", "and fails to start again");
	is_str(st_of("o"), "skipped", "the oneshot is skipped");
	ok(!up[o], "and no longer up");
	ok(inv_ok("skip rerun"), "the counters agree");
}

// a deps:order service that was ready once keeps its dependents when a later start of it fails,
// as it does when it exits
static void test_sim_order_failed_start(void) {
	static const struct gb_svc sv[] = {
		{ .name = "a", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .start_ms = 100, .start_tries = 1, .pflags = NG_PF_ORDER_ONLY } },
		{ .name = "c", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x" },
		GB_ONESHOT("b", "x"),
	};
	static const struct gb_edge e[] = { { 0, 2 }, { 1, 2 } };

	sim_load(sv, 3, e, 2);
	sim_ready(svc_by("a"));
	is_str(sim_ctl("stop a"), "+ a stopped\n", "a deps:order service that was ready stops");
	is_str(sim_ctl("start a"), "- a failed\n", "and fails to start again");
	is_str(st_of("b"), "pending", "its dependent is not skipped");
	sim_ready(svc_by("c"));
	is_str(st_of("b"), "starting", "and starts once its other prerequisite is up");
	ok(inv_ok("order failed start"), "the counters agree");

	sim_load(sv, 3, e, 2);
	sim_advance(200);
	is_str(st_of("a"), "failed", "one that never became ready fails");
	is_str(st_of("b"), "skipped", "and its dependent is skipped");
	ok(inv_ok("order first start"), "the counters agree");
}

// a daemon that reports ready and exits at once is down before start is answered,
// the answer says so and does not wait for the deadline
static void test_sim_start_ready_exit(void) {
	static const struct gb_svc sv[] = {
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .notify = 3, .script = "x", .pol = { .start_ms = 60000 } },
		{ .name = "r", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .restart = 1, .notify = 3, .script = "x", .pol = { .start_ms = 60000 } },
	};
	struct sim_child* c;
	long long t0;
	uint32_t d, r;
	int fd;

	sim_load(sv, 2, NULL, 0);
	d = svc_by("d");
	r = svc_by("r");
	sim_ready(d);
	sim_ready(r);
	sim_ctl("stop d");
	sim_ctl("stop r");

	fd = sim_ctl_send("start d");
	c = kid_main(d);
	(void)!write(c->ntf_w, "\n", 1);
	kid_die(c, 0);
	t0 = fake_ms;
	is_str(sim_ctl_reply(fd), "- d exited after it became ready\n", "start reports a daemon that was ready and is gone");
	ok(fake_ms - t0 < 1000, "without waiting for the start deadline (%lld ms)", fake_ms - t0);
	is_str(st_of("d"), "down", "the daemon is down");

	fd = sim_ctl_send("start r");
	c = kid_main(r);
	(void)!write(c->ntf_w, "\n", 1);
	kid_die(c, 0);
	sim_advance(150);
	sim_ready(r);
	is_str(sim_ctl_reply(fd), "+ r up\n", "start waits for a daemon with restart to come up again");
	ok(inv_ok("start ready exit"), "the counters agree");
}

// a stop that gave up on a process SIGKILL has not ended leaves nothing starting once it exits,
// and a start refused meanwhile goes ahead then
static void test_sim_stale_after_stop(void) {
	static const struct gb_svc sv[] = {
		{ .name = "x", .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x", .pol = { .start_ms = 100, .stop_ms = 100, .start_tries = 3, .retry_ms = 60000 } },
	};
	static const struct gb_svc dv[] = {
		{ .name = "d", .type = NG_TYPE_DAEMON, .onfail = GB_DEFAULT, .restart = 1, .notify = 3, .script = "x", .pol = { .start_ms = 100, .stop_ms = 100 } },
	};
	uint32_t x, d;

	for(int again = 0; again < 2; again++) {
		sim_load(sv, 1, NULL, 0);
		x = svc_by("x");
		kid_main(x)->stubborn = 1;
		sim_advance(200);
		ok(runs[x].stale_pid && runs[x].restart_at, "a start that timed out waits for its process before the retry");
		is_str(sim_ctl("stop x"), "- x did not stop after SIGKILL\n", "a stop gives up on the process");
		is_str(st_of("x"), "starting", "the service is still starting");
		if(again) {
			is_str(sim_ctl("start x"), "- x its previous instance has not exited\n", "a start is refused meanwhile");
			is_str(st_of("x"), "pending", "and leaves the service pending");
		}

		kids_finish();
		sim_step();
		is_str(st_of("x"), again ? "starting" : "pending", again ? "the start goes ahead once the process exits" : "it is pending once the process exits");
		ok(again ? runs[x].pid > 0 : runs[x].pid == 0, again ? "with a new process" : "with no process");
		ok(inv_ok("stale after stop"), "the counters agree");
	}

	sim_load(dv, 1, NULL, 0);
	d = svc_by("d");
	sim_ready(d);
	sim_exit_svc(d, 1 << 8);
	sim_advance(150);
	kid_main(d)->stubborn = 1;
	sim_advance(200);
	ok(runs[d].stale_pid != 0, "a respawned daemon that timed out has a process that has not exited");
	is_str(sim_ctl("stop d"), "- d did not stop after SIGKILL\n", "a stop gives up on it");
	is_str(sim_ctl("start d"), "- d its previous instance has not exited\n", "and a start is refused");
	is_str(st_of("d"), "pending", "which leaves the daemon pending");
	kids_finish();
	sim_step();
	ok(runs[d].pid > 0, "the daemon is started once the process exits");
	ok(inv_ok("stale restart daemon"), "the counters agree");
}

// a stop between start attempts leaves nothing starting, even when what the last attempt left
// in the cgroup does not die
static void test_sim_stop_leftover(void) {
	static const struct gb_svc sv[] = {
		{ .name = "x", .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x", .pol = { .stop_ms = 100, .start_tries = 3, .retry_ms = 60000 } },
	};
	struct sim_child* h;
	uint32_t x;

	sim_load_in(sv, 1, NULL, 0, true);
	x = svc_by("x");
	h = kid_helper(x, false);
	if(!h) {
		abort();
	}

	h->ignore_term = 1;
	h->stubborn = 1;
	sim_exit_svc(x, 1 << 8);
	ok(runs[x].restart_at && cgroup_populated(x) == 1, "a failed attempt leaves a process in the cgroup and a retry pending");
	is_str(sim_ctl("stop x"), "- x did not stop after SIGKILL\n", "a stop cannot empty the cgroup");
	is_str(st_of("x"), "pending", "the service is pending, not starting");
	ok(inv_ok("stop leftover"), "the counters agree");
	kids_finish();
	sim_step();
	has_str(sim_ctl("status x"), ". x pending stopped pid 0\n", "and stays held once the cgroup is empty");
}

// the reply buffer never splits a status line, whatever the length of the name
static void test_sim_status_long(void) {
	enum {
		N = 100
	};
	static char names[N][NG_MAX_NAME + 1];
	static struct gb_svc sv[N];
	const char* r;
	int nl = 0, pids = 0;

	for(uint32_t i = 0; i < N; i++) {
		size_t len = 200 + i * 45 % 56;

		memset(names[i], 'n', len);
		names[i][0] = (char)('a' + i / 26);
		names[i][1] = (char)('a' + i % 26);
		names[i][len] = '\0';
		sv[i] = (struct gb_svc){ .name = names[i], .type = NG_TYPE_ONESHOT, .onfail = GB_DEFAULT, .script = "x" };
	}

	sim_load(sv, N, NULL, 0);
	r = sim_ctl("status");
	for(const char* p = r; (p = strchr(p, '\n')) != NULL; p++) {
		nl++;
	}

	for(const char* p = r; (p = strstr(p, " pid ")) != NULL; p++) {
		pids++;
	}

	is_int(nl, N + 1, "every status line ends in a newline");
	is_int(pids, N, "and none is cut short");
	has_str(r, "+ 100 services, 0 up\n", "the count closes the reply");
}

int main(void) {
	logcap_quiet();
	test_put();
	test_unescape();
	test_rtc_local();
	test_pid_table();
	test_sim_basic();
	test_sim_restart_backoff();
	test_sim_ctl();
	test_sim_refused();
	test_sim_retry_prereq();
	test_sim_stop_in_backoff();
	test_sim_order_target();
	test_sim_order_target_skipped();
	test_sim_resume_stale();
	test_sim_stop_start_timeout();
	test_sim_stop_before_exec();
	test_sim_stop_closes_notify();
	test_sim_skip_rerun();
	test_sim_order_failed_start();
	test_sim_start_ready_exit();
	test_sim_stale_after_stop();
	test_sim_stop_leftover();
	test_sim_status_long();
	sim_reset();

	return tap_done();
}
