/*
 * libhakios.app.dylib: code of ours inside an application, to find out why it dies (see inject.c
 * for how it gets there; build.sh's INJECT names the programs).
 *
 * An application that is launched and gone again in a third of a second leaves nothing behind here:
 * there is no crash reporter in this system, and what it writes on its standard error goes nowhere.
 * This gives it a standard error -- the console -- so that the Swift runtime's last words are read,
 * and says the frames of the stack when a signal kills it, under the dyld shared cache's slide,
 * which `ipsw dyld a2s <cache> <address>` turns back into names.
 */
#include <dispatch/dispatch.h>
#include <notify.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <spawn.h>
#include <sys/stat.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/thread_act.h>
#include <mach/arm/thread_status.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <pthread.h>
#include <CoreFoundation/CoreFoundation.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern const void *_dyld_get_shared_cache_range(size_t *length);

#define CACHE_BASE 0x180000000UL

static uintptr_t slide;
static int console = -1;
static const char *who = "?";

static void
say(const char *text, size_t length)
{
	if (console < 0) {
		console = open("/dev/console", O_WRONLY);
	}
	(void)write(console >= 0 ? console : 2, text, length);
}

static void
killed(int number, siginfo_t *info, void *context)
{
	void *frames[32];
	char line[900];
	int n = backtrace(frames, 32), k;

	(void)context;
	k = snprintf(line, sizeof(line), "hakios: %s: SIGNAL %d at %p (the cache's slide %#lx), the stack:", who, number,
	    info != NULL ? info->si_addr : NULL, (unsigned long)slide);
	for (int i = 0; i < n && k < (int)sizeof(line) - 24; i++) {
		k += snprintf(line + k, sizeof(line) - (size_t)k, " %#lx", (unsigned long)((uintptr_t)frames[i] - slide));
	}
	line[k++] = '\n';
	say(line, (size_t)k);
	signal(number, SIG_DFL);
	raise(number);
}

/*
 * Two things an application does on its way to a download, said out loud. Sileo queues a package and
 * nothing happens: no connection is made and no error is shown, so the question is how far it gets --
 * does it ask UIKit for a background task (a round trip to another daemon, which can wait for ever if
 * that daemon does not answer), and does it ever start a URL session task, for what address.
 */
static unsigned long (*begin_task)(id, SEL, id);
static void (*resume_task)(id, SEL);

static unsigned long
watched_begin_task(id self, SEL cmd, id handler)
{
	unsigned long task;
	char line[160];
	int n;

	n = snprintf(line, sizeof(line), "hakios: %s: asking UIKit for a background task\n", who);
	say(line, (size_t)(n > 0 ? n : 0));
	task = begin_task(self, cmd, handler);
	n = snprintf(line, sizeof(line), "hakios: %s: the background task is %lu\n", who, task);
	say(line, (size_t)(n > 0 ? n : 0));
	return task;
}

static void
watched_resume_task(id self, SEL cmd)
{
	const char *(*string)(id, SEL) = (const char *(*)(id, SEL))objc_msgSend;
	id (*get)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
	const char *url = "?";
	char line[700];
	id request, address, text;
	int n;

	request = get(self, sel_registerName("originalRequest"));
	address = request != NULL ? get(request, sel_registerName("URL")) : NULL;
	text = address != NULL ? get(address, sel_registerName("absoluteString")) : NULL;
	if (text != NULL) {
		url = string(text, sel_registerName("UTF8String"));
	}
	n = snprintf(line, sizeof(line), "hakios: %s: starting a session task for %s\n", who,
	    url != NULL ? url : "?");
	say(line, (size_t)(n > 0 ? n : 0));
	resume_task(self, cmd);
	/*
	 * What became of it, ten seconds on. Sileo's Featured page stayed empty while
	 * its session tasks were started, and neither a completion nor an error was
	 * said anywhere; the task's state (0 running, 1 suspended, 2 cancelling,
	 * 3 completed), its HTTP status and its error name the layer that stops, and
	 * a diagnostic that never fires on this queue says the queue is the stop.
	 */
	/* (this file is C: a block does not retain an id it captures, and the task is
	 * gone ten seconds later unless it is held here.)
	 */
	id (*keep_it)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
	void (*drop_it)(id, SEL) = (void (*)(id, SEL))objc_msgSend;
	id keep = keep_it(self, sel_registerName("retain"));
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
		id task = keep;
		id (*get)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
		long (*integer)(id, SEL) = (long (*)(id, SEL))objc_msgSend;
		BOOL (*responds)(id, SEL, SEL) = (BOOL (*)(id, SEL, SEL))objc_msgSend;
		const char *(*string)(id, SEL) = (const char *(*)(id, SEL))objc_msgSend;
		long state = integer(task, sel_registerName("state"));
		id error = get(task, sel_registerName("error"));
		id response = get(task, sel_registerName("response"));
		long status = -1;
		char errbuf[200] = "none";
		char late[600];
		int m;

		if (response != NULL &&
		    responds(response, sel_registerName("respondsToSelector:"), sel_registerName("statusCode"))) {
			status = integer(response, sel_registerName("statusCode"));
		}
		if (error != NULL) {
			id text = get(error, sel_registerName("localizedDescription"));
			const char *words = text != NULL ? string(text, sel_registerName("UTF8String")) : NULL;

			if (words != NULL) {
				snprintf(errbuf, sizeof(errbuf), "%s", words);
			}
		}
		m = snprintf(late, sizeof(late), "hakios: %s: task after 10 s: state %ld, status %ld, error %s (%p)\n",
		    who, state, status, errbuf, task);
		say(late, (size_t)(m > 0 ? m : 0));
		drop_it(keep, sel_registerName("release"));
	});
}

/*
 * One setting of Sileo's, set for it at every start: "Show Packages From Canister" (ShowProvisional,
 * on by default). Canister is the search service Sileo asks about packages, and where its servers
 * cannot be reached the asking never stops -- 3810 session tasks in two minutes in one run here,
 * and the download of a package never gets its turn among them. With the setting off Sileo keeps to
 * the repositories themselves, which work. The prefix lives in memory and is new at every boot, so
 * there is nowhere to keep this but here. It is done on the main queue, not here in the library's
 * own initializer: at that point Foundation is loaded but has not run its own initializers yet, and
 * asking it for the defaults then kills the application before it says a word.
 */
static void
keep_to_the_repositories(void)
{
	id (*get)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
	id (*from_text)(id, SEL, const char *) = (id (*)(id, SEL, const char *))objc_msgSend;
	void (*set_bool)(id, SEL, signed char, id) = (void (*)(id, SEL, signed char, id))objc_msgSend;
	id defaults = (id)objc_getClass("NSUserDefaults");
	id key = from_text((id)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), "ShowProvisional");

	if (defaults == NULL || key == NULL) {
		return;
	}
	defaults = get(defaults, sel_registerName("standardUserDefaults"));
	if (defaults != NULL) {
		id ingestKey = from_text((id)objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), "CanisterIngest");
		set_bool(defaults, sel_registerName("setBool:forKey:"), 0, key);
		if (ingestKey != NULL) {
			set_bool(defaults, sel_registerName("setBool:forKey:"), 0, ingestKey);
		}
		say("hakios: Sileo: Canister search & ingest prompt disabled\n",
		    sizeof("hakios: Sileo: Canister search & ingest prompt disabled\n") - 1);
	}
}

/*
 * apt-get install, not its simulation (-s...): the one that ends in "Unable to fetch some archives"
 * when Sileo runs it and installs the package when a terminal runs the same command.
 */
static int
apt_install(char *const argv[])
{
	int install = 0;

	if (argv == NULL || argv[0] == NULL || strcmp(argv[0], "apt-get") != 0) {
		return 0;
	}
	for (int i = 1; argv[i] != NULL; i++) {
		if (argv[i][0] == '-' && argv[i][1] == 's') {
			return 0;
		}
		install |= strcmp(argv[i], "install") == 0;
	}
	return install;
}

/*
 * What apt says goes to Sileo, which shows a line of it at most. Run the same apt-get, with the same
 * descriptors, credential and environment, under a shell that first says on the console who it runs
 * as, what lies in apt's archives and what Sileo's index says of the package, and afterwards how apt
 * ended and what the archives hold then. This is how "Unable to fetch some archives" was found: the
 * archives were empty, Sileo's /bin/mv having never run.
 */
static int
spawn_apt_said(pid_t *pid, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr,
    char *const argv[], char *const envp[])
{
	static char script[] =
	    "exec 7>/dev/console; J=/var/jb\n"
	    "echo \"hakios: apt-get runs as $($J/usr/bin/id), in $(pwd)\" >&7\n"
	    "$J/bin/ls -ln $J/var/cache/apt/archives $J/var/lib/apt/sileolists >&7 2>&1\n"
	    "for a in \"$@\"; do case $a in -*|install) ;; *) p=${a%%=*}\n"
	    "  echo \"hakios: $p in sileolists:\" >&7\n"
	    "  $J/usr/bin/grep -h -A30 \"^Package: $p\\$\" $J/var/lib/apt/sileolists/*Packages 2>&1 | $J/usr/bin/head -40 >&7 ;; esac; done\n"
	    "$J/usr/bin/apt-get \"$@\"\n"
	    "s=$?; echo \"hakios: apt-get exits $s; its archives after:\" >&7\n"
	    "$J/bin/ls -ln $J/var/cache/apt/archives >&7 2>&1; exit $s\n";
	char *wrapped[96];
	int k = 0;

	for (int i = 0; envp != NULL && envp[i] != NULL; i++) {
		char line[600];
		int n = snprintf(line, sizeof(line), "hakios: %s: apt-get's environment: %s\n", who, envp[i]);

		say(line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
	}
	wrapped[k++] = "sh";
	wrapped[k++] = "-c";
	wrapped[k++] = script;
	wrapped[k++] = "apt-get";
	for (int i = 1; argv[i] != NULL && k < 95; i++) {
		wrapped[k++] = argv[i];
	}
	wrapped[k] = NULL;
	return posix_spawn(pid, "/var/jb/bin/sh", actions, attr, wrapped, envp);
}

/*
 * Every program the application starts, with its arguments. Sileo does everything to the system by
 * spawning its set-user-ID helper, which execs apt or dpkg; the arguments are the whole question
 * when apt's answer to Sileo differs from apt's answer on the command line.
 */
static int
watched_spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions,
    const posix_spawnattr_t *attr, char *const argv[], char *const envp[])
{
	char line[1200];
	int n = snprintf(line, sizeof(line), "hakios: %s: (uid %d) spawns %s", who, (int)getuid(),
	    path != NULL ? path : "?");

	for (int i = 0; argv != NULL && argv[i] != NULL && n < (int)sizeof(line) - 40; i++) {
		n += snprintf(line + n, sizeof(line) - (size_t)n, " %s", argv[i]);
	}
	/*
	 * The size of what it is about to move, while the file is still there: apt refuses the
	 * package Sileo puts in its archives ("Unable to fetch some archives") and takes the very
	 * same package when apt itself fetched it, so the first thing to know is whether the file
	 * is whole.
	 */
	if (argv != NULL && argv[0] != NULL && strcmp(argv[0], "mv") == 0 && argv[1] != NULL) {
		struct stat st;

		if (stat(argv[1], &st) == 0) {
			n += snprintf(line + n, sizeof(line) - (size_t)n, " [%lld bytes]", (long long)st.st_size);
		} else {
			n += snprintf(line + n, sizeof(line) - (size_t)n, " [no such file]");
		}
	}
	n += snprintf(line + n, sizeof(line) - (size_t)n, "\n");
	say(line, (size_t)n);
	if (apt_install(argv)) {
		return spawn_apt_said(pid, actions, attr, argv, envp);
	}
	n = posix_spawn(pid, path, actions, attr, argv, envp);
	if (n != 0) {
		char said[300];
		int k = snprintf(said, sizeof(said), "hakios: %s: ... and that spawn failed: %s\n", who, strerror(n));

		say(said, (size_t)(k < (int)sizeof(said) ? k : (int)sizeof(said) - 1));
	}
	return n;
}

/*
 * A file the application moves or copies itself (NSFileManager, under Swift's FileManager), when it
 * fails: from where, to where, and what the error says. Sileo moves each download into place this
 * way, and says only "The operation couldn't be completed. No such file or directory".
 */
static const char *
text_of(id object)
{
	id (*get)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
	const char *(*utf8)(id, SEL) = (const char *(*)(id, SEL))objc_msgSend;
	id text;

	if (object == NULL) {
		return "(nil)";
	}
	text = (class_respondsToSelector(object_getClass(object), sel_registerName("path")) ?
	    get(object, sel_registerName("path")) : get(object, sel_registerName("description")));
	return text != NULL ? utf8(text, sel_registerName("UTF8String")) : "?";
}

static signed char (*move_url)(id, SEL, id, id, id *), (*copy_url)(id, SEL, id, id, id *);
static signed char (*move_path)(id, SEL, id, id, id *), (*copy_path)(id, SEL, id, id, id *);

static signed char
file_said(const char *what, signed char ok, id from, id to, id error)
{
	if (!ok) {
		char line[1400];
		int n = snprintf(line, sizeof(line), "hakios: %s: %s %s -> %s failed: %s\n", who, what, text_of(from),
		    text_of(to), error != NULL ? text_of(error) : "(no error given)");

		say(line, (size_t)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
	}
	return ok;
}

static signed char
watched_move_url(id self, SEL cmd, id from, id to, id *error)
{
	id mine = NULL;
	signed char ok = move_url(self, cmd, from, to, error != NULL ? error : &mine);

	return file_said("moveItemAtURL", ok, from, to, error != NULL ? *error : mine);
}

static signed char
watched_copy_url(id self, SEL cmd, id from, id to, id *error)
{
	id mine = NULL;
	signed char ok = copy_url(self, cmd, from, to, error != NULL ? error : &mine);

	return file_said("copyItemAtURL", ok, from, to, error != NULL ? *error : mine);
}

static signed char
watched_move_path(id self, SEL cmd, id from, id to, id *error)
{
	id mine = NULL;
	signed char ok = move_path(self, cmd, from, to, error != NULL ? error : &mine);

	return file_said("moveItemAtPath", ok, from, to, error != NULL ? *error : mine);
}

static signed char
watched_copy_path(id self, SEL cmd, id from, id to, id *error)
{
	id mine = NULL;
	signed char ok = copy_path(self, cmd, from, to, error != NULL ? error : &mine);

	return file_said("copyItemAtPath", ok, from, to, error != NULL ? *error : mine);
}

__attribute__((used)) static struct {
	const void *ours, *theirs;
} spawn_interpose __attribute__((section("__DATA,__interpose"))) = {
	(const void *)watched_spawn, (const void *)posix_spawn
};

/* Put ours in the place of a method, keeping the one that was there. */
static void
watch(const char *name, const char *selector, IMP ours, void *theirs)
{
	Class class = objc_getClass(name);
	Method method = class != NULL ? class_getInstanceMethod(class, sel_registerName(selector)) : NULL;

	if (method != NULL && method_getImplementation(method) != ours) {
		*(IMP *)theirs = method_setImplementation(method, ours);
	}
}

/*
 * The screen must not go to sleep under a scene. The 08:40 run's package page was driven for
 * six GET rounds and then found locked at 600 s (8:51's lock screen), so the taps that follow
 * -- the sheet's dismissal, the queue's bar, Confirm -- all landed on the lock screen and
 * nothing was installed. An application that says its idle timer is off keeps SpringBoard from
 * locking while it is in front; UIApplication is not there yet when this library loads, so the
 * ask is repeated on the main queue until it is.
 */
static void
stay_awake(void)
{
	Class application = objc_getClass("UIApplication");

	if (application != Nil) {
		id shared = ((id (*)(id, SEL))objc_msgSend)((id)application, sel_registerName("sharedApplication"));

		if (shared != nil) {
			((void (*)(id, SEL, BOOL))objc_msgSend)(shared, sel_registerName("setIdleTimerDisabled:"), YES);
			say("hakios: Sileo: the idle timer is off; the screen stays awake under the scene\n",
			    sizeof("hakios: Sileo: the idle timer is off; the screen stays awake under the scene\n") - 1);
			return;
		}
	}
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
		stay_awake();
	});
}

/*
 * The package page has no way out of itself. Sileo 2.5 opens it as NativePackageViewController, whose
 * modal "Done" button is commented out in the source, so only the sheet's own drag can close it --
 * and the scene's injected touches, three shapes of them (a slow grabber drag, a drag of the page's
 * top, another grabber drag), did not: the 09:23 run's 780 s screenshot still has the sheet over the
 * tab bar, the package queued, and no way to reach the queue's bar and Confirm.
 *
 * So the application closes it itself: a Darwin notification, "com.hakios.close-sheet", which the
 * scene posts with rwtouch notify, dismisses whatever is presented over the window's root.
 */
static void
close_presented(void)
{
	Class application = objc_getClass("UIApplication");
	id shared, window, root, top;

	if (application == Nil) {
		return;
	}
	shared = ((id (*)(id, SEL))objc_msgSend)((id)application, sel_registerName("sharedApplication"));
	window = shared != nil ? ((id (*)(id, SEL))objc_msgSend)(shared, sel_registerName("keyWindow")) : nil;
	root = window != nil ? ((id (*)(id, SEL))objc_msgSend)(window, sel_registerName("rootViewController")) : nil;
	for (top = root; top != nil;) {
		id presented = ((id (*)(id, SEL))objc_msgSend)(top, sel_registerName("presentedViewController"));

		if (presented == nil) {
			break;
		}
		top = presented;
	}
	if (root == nil || top == nil || top == root) {
		say("hakios: Sileo: close-sheet asked, nothing is presented\n",
		    sizeof("hakios: Sileo: close-sheet asked, nothing is presented\n") - 1);
		return;
	}
	((void (*)(id, SEL, BOOL, id))objc_msgSend)(top, sel_registerName("dismissViewControllerAnimated:completion:"), YES, nil);
	say("hakios: Sileo: close-sheet: the page on top was dismissed\n",
	    sizeof("hakios: Sileo: close-sheet: the page on top was dismissed\n") - 1);
}

/*
 * Sileo UX fixes:
 *  1) Skip _TtC5Sileo21PrivacyViewController (Canister Download Analytics consent):
 *     Canister is unreachable from mainland China and its Accept button at y=0.90
 *     collides with the home indicator. Auto-dismissing it keeps first-run clean.
 *  2) Add a native "Done" (完成) leftBarButtonItem on modal _TtC5Sileo27NativePackageViewController:
 *     Sileo 2.5 commented out its modal Done button, trapping users on package sheets.
 */
static void (*orig_present_vc)(id, SEL, id, BOOL, id);
static void (*orig_onboard_did_appear)(id, SEL, BOOL);

static int
cls_is_sileo_privacy(const char *cls)
{
	if (cls == NULL) {
		return 0;
	}
	return strstr(cls, "PrivacyViewController") != NULL ||
	    strstr(cls, "OnboardingViewController") != NULL;
}

static int
is_sileo_privacy_vc(id vc)
{
	if (vc == nil) {
		return 0;
	}
	if (cls_is_sileo_privacy(class_getName(object_getClass(vc)))) {
		return 1;
	}
	if (class_respondsToSelector(object_getClass(vc), sel_registerName("topViewController"))) {
		id top = ((id (*)(id, SEL))objc_msgSend)(vc, sel_registerName("topViewController"));
		if (top != nil && cls_is_sileo_privacy(class_getName(object_getClass(top)))) {
			return 1;
		}
	}
	if (class_respondsToSelector(object_getClass(vc), sel_registerName("viewControllers"))) {
		id arr = ((id (*)(id, SEL))objc_msgSend)(vc, sel_registerName("viewControllers"));
		if (arr != nil && ((unsigned long (*)(id, SEL))objc_msgSend)(arr, sel_registerName("count")) > 0) {
			id first = ((id (*)(id, SEL, unsigned long))objc_msgSend)(arr, sel_registerName("objectAtIndex:"), 0UL);
			if (first != nil && cls_is_sileo_privacy(class_getName(object_getClass(first)))) {
				return 1;
			}
		}
	}
	return 0;
}

static void
watched_present_vc(id self, SEL cmd, id vc, BOOL animated, id completion)
{
	if (is_sileo_privacy_vc(vc)) {
		say("hakios: Sileo: skipped Canister Onboarding/Privacy modal\n",
		    sizeof("hakios: Sileo: skipped Canister Onboarding/Privacy modal\n") - 1);
		if (completion != nil) {
			((void (^)(void))completion)();
		}
		return;
	}
	orig_present_vc(self, cmd, vc, animated, completion);
}

static void
watched_onboard_did_appear(id self, SEL cmd, BOOL animated)
{
	orig_onboard_did_appear(self, cmd, animated);
	if (!cls_is_sileo_privacy(class_getName(object_getClass(self)))) {
		return;
	}
	say("hakios: Sileo: auto-dismissing Canister OnboardingViewController\n",
	    sizeof("hakios: Sileo: auto-dismissing Canister OnboardingViewController\n") - 1);
	((void (*)(id, SEL, BOOL, id))objc_msgSend)(self, sel_registerName("dismissViewControllerAnimated:completion:"), NO, nil);
}

static void (*orig_pkg_view_will_appear)(id, SEL, BOOL);

static void
hakios_dismiss_pkg_sheet(id self, SEL _cmd)
{
	(void)_cmd;
	((void (*)(id, SEL, BOOL, id))objc_msgSend)(self, sel_registerName("dismissViewControllerAnimated:completion:"), YES, nil);
}

static void
watched_pkg_view_will_appear(id self, SEL cmd, BOOL animated)
{
	orig_pkg_view_will_appear(self, cmd, animated);
	id nav = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("navigationController"));
	id presenter = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("presentingViewController"));
	if (presenter == nil && nav != nil) {
		presenter = ((id (*)(id, SEL))objc_msgSend)(nav, sel_registerName("presentingViewController"));
	}
	if (presenter == nil) {
		return;
	}
	id navItem = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("navigationItem"));
	if (navItem == nil) {
		return;
	}
	id existing = ((id (*)(id, SEL))objc_msgSend)(navItem, sel_registerName("leftBarButtonItem"));
	if (existing != nil) {
		return;
	}
	Class barBtnCls = objc_getClass("UIBarButtonItem");
	if (barBtnCls == Nil) {
		return;
	}
	id btn = ((id (*)(id, SEL))objc_msgSend)((id)barBtnCls, sel_registerName("alloc"));
	/* UIBarButtonSystemItemDone = 0 */
	btn = ((id (*)(id, SEL, long, id, SEL))objc_msgSend)(btn,
	    sel_registerName("initWithBarButtonSystemItem:target:action:"),
	    0L, self, sel_registerName("hakios_dismissPackageSheet"));
	if (btn != nil) {
		((void (*)(id, SEL, id))objc_msgSend)(navItem, sel_registerName("setLeftBarButtonItem:"), btn);
		((void (*)(id, SEL))objc_msgSend)(btn, sel_registerName("release"));
	}
}

static int sileo_present_hooked, sileo_onboard_hooked, sileo_pkg_hooked;

static void
install_sileo_ui_fixes(void)
{
	if (!sileo_present_hooked) {
		watch("UIViewController", "presentViewController:animated:completion:", (IMP)watched_present_vc, &orig_present_vc);
		if (orig_present_vc != NULL) {
			sileo_present_hooked = 1;
		}
	}
	if (!sileo_onboard_hooked) {
		Class onboardCls = objc_getClass("_TtC10Onboarding24OnboardingViewController");
		if (onboardCls != Nil) {
			SEL sel = sel_registerName("viewDidAppear:");
			Method m = class_getInstanceMethod(onboardCls, sel);
			if (m != NULL) {
				IMP cur = method_getImplementation(m);
				if (class_addMethod(onboardCls, sel, (IMP)watched_onboard_did_appear, method_getTypeEncoding(m))) {
					orig_onboard_did_appear = (void (*)(id, SEL, BOOL))cur;
				} else if (cur != (IMP)watched_onboard_did_appear) {
					orig_onboard_did_appear = (void (*)(id, SEL, BOOL))method_setImplementation(m, (IMP)watched_onboard_did_appear);
				}
				if (orig_onboard_did_appear != NULL) {
					sileo_onboard_hooked = 1;
				}
			}
		}
	}
	if (!sileo_pkg_hooked) {
		Class pkgCls = objc_getClass("_TtC5Sileo27NativePackageViewController");
		if (pkgCls != Nil) {
			class_addMethod(pkgCls, sel_registerName("hakios_dismissPackageSheet"),
			    (IMP)hakios_dismiss_pkg_sheet, "v@:");
			watch("_TtC5Sileo27NativePackageViewController", "viewWillAppear:",
			    (IMP)watched_pkg_view_will_appear, &orig_pkg_view_will_appear);
			sileo_pkg_hooked = 1;
			say("hakios: Sileo: installed modal Done button + Onboarding/Privacy skip\n",
			    sizeof("hakios: Sileo: installed modal Done button + Onboarding/Privacy skip\n") - 1);
		}
	}
}

/*
 * The application's main thread, sampled: where its frames and its launch go. Sileo's first
 * frame after a language change takes a minute or more (a black window), and its scrolling
 * commits about twenty frames a second while the window server waits -- both are the main
 * thread's own work, so a sample of its program counter every twenty milliseconds says where.
 * Boot-arg appprof=1; a summary every five seconds for two minutes.
 */
static mach_port_t appprof_main;        /* (the main thread's port, taken in the constructor) */
static unsigned appprof_rounds = 24;     /* five seconds a round: appprof_secs=N changes it (max 900 s) */

static void *
appprof_thread(__unused void *argument)
{
	uintptr_t buckets[96];
	unsigned counts[96], used;
	char line[900];

	for (unsigned round = 0; round < appprof_rounds; round++) {
		used = 0;
		memset(counts, 0, sizeof(counts));
		for (unsigned sample = 0; sample < 250; sample++) {
			arm_thread_state64_t state;
			mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
			uintptr_t pc = 0;

			if (thread_get_state(appprof_main, ARM_THREAD_STATE64, (thread_state_t)&state, &count) == KERN_SUCCESS) {
				pc = (uintptr_t)__darwin_arm_thread_state64_get_pc(state);
			}
			if (pc != 0) {
				uintptr_t key = pc & ~(uintptr_t)15;
				unsigned at;

				for (at = 0; at < used; at++) {
					if (buckets[at] == key) {
						break;
					}
				}
				if (at == used && used < 96) {
					buckets[used++] = key;
				}
				if (at < 96) {
					counts[at]++;
				}
			}
			usleep(20000);
		}
		{
			size_t k = (size_t)snprintf(line, sizeof(line), "hakios: %s prof: %u sites in 5 s;", who, used);

			for (unsigned rank = 0; rank < 8; rank++) {
				unsigned best = 0, best_count = 0;
				Dl_info info;

				for (unsigned at = 0; at < used; at++) {
					if (counts[at] > best_count) {
						best = at;
						best_count = counts[at];
					}
				}
				if (best_count == 0) {
					break;
				}
				if (dladdr((void *)buckets[best], &info) != 0 && info.dli_fname != NULL) {
					const char *base = strrchr(info.dli_fname, '/');

					k += (size_t)snprintf(line + k, sizeof(line) - k, " %s+%#lx %u;",
					    info.dli_sname != NULL ? info.dli_sname : (base != NULL ? base + 1 : info.dli_fname),
					    info.dli_sname != NULL ? (unsigned long)(buckets[best] - (uintptr_t)info.dli_saddr) :
					                            (unsigned long)(buckets[best] - (uintptr_t)info.dli_fbase), best_count);
				} else {
					k += (size_t)snprintf(line + k, sizeof(line) - k, " %#lx %u;", (unsigned long)buckets[best], best_count);
				}
				counts[best] = 0;
			}
			k += (size_t)snprintf(line + k, sizeof(line) - k, "\n");
			say(line, k);
		}
	}
	return NULL;
}

static void
appprof_start(void)
{
	char arguments[1024];
	size_t size = sizeof(arguments) - 1;
	pthread_t thread;

	appprof_main = mach_thread_self();      /* (this runs on the main thread) */
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) != 0) {
		return;
	}
	arguments[size] = 0;
	if (strstr(arguments, "appprof=1") == NULL) {
		return;
	}
	{
		const char *asked = strstr(arguments, "appprof_secs=");

		if (asked != NULL) {
			unsigned long seconds = strtoul(asked + strlen("appprof_secs="), NULL, 10);

			if (seconds >= 5) {
				appprof_rounds = (unsigned)(seconds / 5);
				if (appprof_rounds > 180) {
					appprof_rounds = 180;
				}
			}
		}
	}
	if (pthread_create(&thread, NULL, appprof_thread, NULL) == 0) {
		pthread_detach(thread);
		say("hakios: app prof: the main thread sampled 50 times a second (appprof=1)\n",
		    sizeof("hakios: app prof: the main thread sampled 50 times a second (appprof=1)\n") - 1);
	}
}

/*
 * The main thread of a launch that never draws: Sileo's restart after a language change or
 * an install blocks it in a plain connect() to a host that does not answer, for as long as
 * the system's SYN retries take (a minute and more); the sampled program counter sat in
 * __connect for whole summaries. Every internet connect of this process is made
 * non-blocking with a three-second wait instead, so an unreachable host fails and the
 * application goes on to its first frame. The wait is well above a local network's round
 * trip and only ever cuts off a connect that was not completing anyway.
 */
#define CONNECT_WAIT_SECONDS 2

static int (*real_connect)(int, const struct sockaddr *, socklen_t);

static int
bounded_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	int flags, result;

	if (real_connect == NULL) {
		real_connect = (int (*)(int, const struct sockaddr *, socklen_t))dlsym(RTLD_NEXT, "connect");
	}
	if (real_connect == NULL) {
		errno = ENOSYS;
		return -1;
	}
	if (address == NULL || (address->sa_family != AF_INET && address->sa_family != AF_INET6)) {
		return real_connect(fd, address, length);
	}
	flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || (flags & O_NONBLOCK) != 0) {
		return real_connect(fd, address, length);
	}
	(void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	result = real_connect(fd, address, length);
	if (result < 0 && errno == EINPROGRESS) {
		fd_set writes, errors;
		struct timeval timeout = { CONNECT_WAIT_SECONDS, 0 };
		int selected;

		FD_ZERO(&writes);
		FD_ZERO(&errors);
		FD_SET(fd, &writes);
		FD_SET(fd, &errors);
		selected = select(fd + 1, NULL, &writes, &errors, &timeout);
		if (selected > 0) {
			int error = 0;
			socklen_t width = sizeof(error);

			(void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &width);
			if (error == 0) {
				result = 0;
			} else {
				errno = error;
				result = -1;
			}
		} else if (selected == 0) {
			char words[160];
			char where[64] = "?";
			int k;

			if (address->sa_family == AF_INET) {
				const struct sockaddr_in *four = (const struct sockaddr_in *)address;
				uint8_t *bytes = (uint8_t *)&four->sin_addr.s_addr;

				snprintf(where, sizeof(where), "%u.%u.%u.%u:%u", bytes[0], bytes[1], bytes[2], bytes[3],
				    ntohs(four->sin_port));
			} else {
				const struct sockaddr_in6 *six = (const struct sockaddr_in6 *)address;
				char text[INET6_ADDRSTRLEN] = "?";

				(void)inet_ntop(AF_INET6, &six->sin6_addr, text, sizeof(text));
				snprintf(where, sizeof(where), "[%s]:%u", text, ntohs(six->sin6_port));
			}
			k = snprintf(words, sizeof(words), "hakios: %s: connect to %s not answered in %d s; given up\n",
			    who, where, CONNECT_WAIT_SECONDS);
			say(words, (size_t)(k > 0 ? k : 0));
			errno = ETIMEDOUT;
			result = -1;
		}
	}
	(void)fcntl(fd, F_SETFL, flags);
	return result;
}

static int (*real_connectx)(int, const void *, unsigned, unsigned, const void *, unsigned, size_t *, unsigned *);

static int
bounded_connectx(int fd, const void *endpoints, unsigned associd, unsigned flags, const void *iov, unsigned iovcnt,
    size_t *length, unsigned *connid)
{
	const struct sockaddr *address = NULL;
	const void *destination;

	if (real_connectx == NULL) {
		real_connectx = (int (*)(int, const void *, unsigned, unsigned, const void *, unsigned, size_t *, unsigned *))
		    dlsym(RTLD_NEXT, "connectx");
	}
	if (real_connectx == NULL) {
		errno = ENOSYS;
		return -1;
	}
	/* (a sa_endpoints_t: source, destination, interface -- only the destination is read here) */
	if (endpoints != NULL) {
		uintptr_t *fields = (uintptr_t *)endpoints;

		destination = (const void *)fields[0];
		if (destination != NULL) {
			address = (const struct sockaddr *)destination;
		}
	}
	if (address != NULL && (address->sa_family == AF_INET || address->sa_family == AF_INET6)) {
		int flags_now = fcntl(fd, F_GETFL, 0);
		int result;

		if (flags_now >= 0 && (flags_now & O_NONBLOCK) == 0) {
			(void)fcntl(fd, F_SETFL, flags_now | O_NONBLOCK);
			result = real_connectx(fd, endpoints, associd, flags, iov, iovcnt, length, connid);
			if (result < 0 && errno == EINPROGRESS) {
				fd_set writes, errors;
				struct timeval timeout = { CONNECT_WAIT_SECONDS, 0 };
				int selected;

				FD_ZERO(&writes);
				FD_ZERO(&errors);
				FD_SET(fd, &writes);
				FD_SET(fd, &errors);
				selected = select(fd + 1, NULL, &writes, &errors, &timeout);
				if (selected == 0) {
					char words[160];
					char where[64] = "?";
					int k;

					if (address->sa_family == AF_INET) {
						const struct sockaddr_in *four = (const struct sockaddr_in *)address;
						uint8_t *bytes = (uint8_t *)&four->sin_addr.s_addr;

						snprintf(where, sizeof(where), "%u.%u.%u.%u:%u", bytes[0], bytes[1], bytes[2], bytes[3],
						    ntohs(four->sin_port));
					} else {
						const struct sockaddr_in6 *six = (const struct sockaddr_in6 *)address;
						char text[INET6_ADDRSTRLEN] = "?";

						(void)inet_ntop(AF_INET6, &six->sin6_addr, text, sizeof(text));
						snprintf(where, sizeof(where), "[%s]:%u", text, ntohs(six->sin6_port));
					}
					k = snprintf(words, sizeof(words),
					    "hakios: %s: connectx to %s not answered in %d s; given up\n", who, where, CONNECT_WAIT_SECONDS);
					say(words, (size_t)(k > 0 ? k : 0));
					errno = ETIMEDOUT;
					result = -1;
				} else if (selected > 0) {
					int error = 0;
					socklen_t width = sizeof(error);

					(void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &width);
					if (error == 0) {
						result = 0;
					} else {
						errno = error;
						result = -1;
					}
				}
			}
			(void)fcntl(fd, F_SETFL, flags_now);
			return result;
		}
	}
	return real_connectx(fd, endpoints, associd, flags, iov, iovcnt, length, connid);
}

__attribute__((used)) static struct { const void *replacement; const void *replacee; }
connect_interposer __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)bounded_connect, (const void *)connect },
	{ (const void *)bounded_connectx, (const void *)connectx },
};

__attribute__((constructor))
static void
hakios_app_init(void)
{
	static const int signals[] = { SIGTRAP, SIGABRT, SIGILL, SIGSEGV, SIGBUS, SIGSYS };
	struct sigaction action = { 0 };
	const char *name = getprogname();
	char line[200];
	size_t length = 0;
	int n;

	if (name == NULL) {
		return;
	}
	who = name;
	appprof_start();
	slide = (uintptr_t)_dyld_get_shared_cache_range(&length) - CACHE_BASE;
	/*
	 * An application's standard error goes nowhere here, and that is where the Swift runtime says
	 * what it is about to die of ("Fatal error: ..."), so it is pointed at the console.
	 */
	console = open("/dev/console", O_WRONLY);
	if (console >= 0) {
		dup2(console, 2);
	}
	action.sa_sigaction = killed;
	action.sa_flags = SA_SIGINFO | SA_NODEFER | SA_RESETHAND;
	sigemptyset(&action.sa_mask);
	for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) {
		sigaction(signals[i], &action, NULL);
	}
	if (strcmp(name, "Sileo") == 0) {
		dispatch_async(dispatch_get_main_queue(), ^{ keep_to_the_repositories(); });
		dispatch_async(dispatch_get_main_queue(), ^{ stay_awake(); });
		dispatch_async(dispatch_get_main_queue(), ^{ install_sileo_ui_fixes(); });
		{
			int token = 0;

			notify_register_dispatch("com.hakios.close-sheet", &token, dispatch_get_main_queue(), ^(int which) {
				(void)which;
				close_presented();
			});
		}
		{
			int token = 0;

			notify_register_dispatch("com.hakios.language-de", &token, dispatch_get_main_queue(), ^(int which) {
				const char *words = "hakios: Sileo: language set to de, exiting as its Apply Changes does\n";

				(void)which;
				CFPreferencesSetAppValue(CFSTR("UseSystemLanguage"), kCFBooleanFalse, CFSTR("org.coolstar.SileoStore"));
				CFPreferencesSetAppValue(CFSTR("SelectedLanguage"), CFSTR("de"), CFSTR("org.coolstar.SileoStore"));
				CFPreferencesAppSynchronize(CFSTR("org.coolstar.SileoStore"));
				say(words, sizeof("hakios: Sileo: language set to de, exiting as its Apply Changes does\n") - 1);
				exit(0);
			});
		}
		/*
		 * Whether the process may use the network at all. Sileo's URL session
		 * says "offline" for every task while apt, from the same Wi-Fi, fetches
		 * the same repositories: a raw socket here tells a denied process (an
		 * error not 0) from a path CFNetwork judges unsatisfied (0, connected).
		 */
		{
			int sock = socket(AF_INET, SOCK_STREAM, 0);
			struct sockaddr_in address = { 0 };
			int connected = -1, error = 0;
			char words[200];
			int k;

			address.sin_family = AF_INET;
			address.sin_port = htons(443);
			address.sin_addr.s_addr = htonl(0x01010101UL);
			if (sock >= 0) {
				connected = connect(sock, (struct sockaddr *)&address, sizeof(address));
				error = errno;
				close(sock);
			}
			k = snprintf(words, sizeof(words), "hakios: %s: socket to 1.1.1.1:443: fd %d, connect %d, errno %d\n",
			    who, sock, connected, error);
			say(words, (size_t)(k > 0 ? k : 0));
			/* (and the names it will ask for, and the gateway next door: a name
			 * that resolves and a port that answers or refuses says the process's
			 * DNS and routing work, whatever CFNetwork makes of the path.) */
			{
				struct addrinfo hints = { 0 }, *found = NULL;
				int gai;

				hints.ai_family = AF_INET;
				hints.ai_socktype = SOCK_STREAM;
				gai = getaddrinfo("apt.procurs.us", "443", &hints, &found);
				if (found != NULL) {
					freeaddrinfo(found);
				}
				k = snprintf(words, sizeof(words), "hakios: %s: getaddrinfo apt.procurs.us: %d (%s)\n",
				    who, gai, gai_strerror(gai));
				say(words, (size_t)(k > 0 ? k : 0));
			}
			{
				struct sockaddr_in gateway = { 0 };
				struct pollfd wait = { 0 };
				socklen_t width = sizeof(error);
				int gsocket = socket(AF_INET, SOCK_STREAM, 0), answer = -1, then = 0;

				gateway.sin_family = AF_INET;
				gateway.sin_port = htons(80);
				gateway.sin_addr.s_addr = htonl(0xc0a80001UL);
				if (gsocket >= 0) {
					(void)fcntl(gsocket, F_SETFL, O_NONBLOCK);
					answer = connect(gsocket, (struct sockaddr *)&gateway, sizeof(gateway));
					then = errno;
					if (answer < 0 && then == EINPROGRESS) {
						wait.fd = gsocket;
						wait.events = POLLOUT;
						answer = poll(&wait, 1, 2000) > 0 ? 0 : -1;
						then = 0;
						(void)getsockopt(gsocket, SOL_SOCKET, SO_ERROR, &then, &width);
					}
					close(gsocket);
				}
				k = snprintf(words, sizeof(words), "hakios: %s: gateway 192.168.0.1:80: socket %d, connect %d, errno %d\n",
				    who, gsocket, answer, then);
				say(words, (size_t)(k > 0 ? k : 0));
			}
		}
	}
	watch("UIApplication", "beginBackgroundTaskWithExpirationHandler:", (IMP)watched_begin_task, &begin_task);
	/*
	 * NSURLSessionTask alone: its subclasses inherit the very same method, and watching it twice
	 * would leave ours as the "original" of itself -- a call that never returns.
	 */
	watch("NSURLSessionTask", "resume", (IMP)watched_resume_task, &resume_task);
	watch("NSFileManager", "moveItemAtURL:toURL:error:", (IMP)watched_move_url, &move_url);
	watch("NSFileManager", "copyItemAtURL:toURL:error:", (IMP)watched_copy_url, &copy_url);
	watch("NSFileManager", "moveItemAtPath:toPath:error:", (IMP)watched_move_path, &move_path);
	watch("NSFileManager", "copyItemAtPath:toPath:error:", (IMP)watched_copy_path, &copy_path);
	n = snprintf(line, sizeof(line), "hakios: %s: started as uid %d (effective %d), watching for what kills it\n",
	    name, (int)getuid(), (int)geteuid());
	say(line, (size_t)(n > 0 ? n : 0));
}
