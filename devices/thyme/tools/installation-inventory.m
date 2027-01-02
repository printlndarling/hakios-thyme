/* The USB installation proxy reads the live LaunchServices registry. */
#import <Foundation/Foundation.h>

#include "installation-inventory.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

extern char **environ;

#define AFC_STAGING_ROOT "/private/var/tmp/hakios-afc"
#define APPS_INSTALL_ROOT "/var/jb/Applications"
#define LDID_PATH "/var/jb/Applications/TrollStore.app/ldid"
#define UICACHE_PATH "/var/jb/usr/bin/uicache"

@interface LSApplicationWorkspace : NSObject
+ (instancetype)defaultWorkspace;
- (NSArray *)allInstalledApplications;
- (NSArray *)allApplications;
@end

@interface LSApplicationProxy : NSObject
@property(readonly) NSString *applicationIdentifier;
@property(readonly) NSString *applicationType;
@property(readonly) NSURL *bundleURL;
@property(readonly) NSURL *dataContainerURL;
- (NSString *)localizedNameForContext:(id)context;
@end

static NSArray<LSApplicationProxy *> *
installed_applications(void)
{
	Class workspace_class = NSClassFromString(@"LSApplicationWorkspace");
	LSApplicationWorkspace *workspace = [workspace_class defaultWorkspace];
	// Include registered embedded apps, as uicache does.
	if ([workspace respondsToSelector:@selector(allApplications)]) {
		return [workspace allApplications];
	}
	if ([workspace respondsToSelector:@selector(allInstalledApplications)]) {
		return [workspace allInstalledApplications];
	}
	return nil;
}

static NSString *
bounded_string(id value, NSUInteger limit)
{
	return [value isKindOfClass:NSString.class] && [value length] > 0 && [value length] <= limit ? value : nil;
}

static NSDictionary *
app_record(LSApplicationProxy *app, NSString *identifier, NSString *type, NSArray *attributes)
{
	NSURL *url = [app bundleURL];
	NSString *path = url.isFileURL ? bounded_string(url.path, 1024) : nil;
	if (!path || ![path.pathExtension isEqualToString:@"app"]) return nil;

	NSDictionary *info = [[NSBundle bundleWithURL:url] infoDictionary];
	NSMutableDictionary *record = [NSMutableDictionary dictionaryWithObject:identifier forKey:@"CFBundleIdentifier"];
	for (NSString *key in @[@"CFBundleName", @"CFBundleDisplayName", @"CFBundleExecutable",
	    @"CFBundleVersion", @"CFBundleShortVersionString"]) {
		NSString *value = bounded_string(info[key], 256);
		if (value) record[key] = value;
	}
	if (!record[@"CFBundleDisplayName"] && [app respondsToSelector:@selector(localizedNameForContext:)]) {
		NSString *name = bounded_string([app localizedNameForContext:nil], 256);
		if (name) record[@"CFBundleDisplayName"] = name;
	}
	if (type) record[@"ApplicationType"] = type;
	if ([info[@"UIFileSharingEnabled"] isKindOfClass:NSNumber.class]) {
		record[@"UIFileSharingEnabled"] = info[@"UIFileSharingEnabled"];
	}
	record[@"Path"] = path;
	if (!attributes) return record;

	NSMutableDictionary *selected = [NSMutableDictionary dictionary];
	for (NSString *key in attributes) {
		id value = record[key];
		if (value) selected[key] = value;
	}
	return selected;
}

static BOOL
is_string_array(id value, NSUInteger limit)
{
	if (![value isKindOfClass:NSArray.class] || [value count] > limit) return NO;
	for (id item in value) {
		if (!bounded_string(item, 256)) return NO;
	}
	return YES;
}

static size_t
encode_frame(NSDictionary *response, uint8_t *output, size_t capacity)
{
	NSData *data = [NSPropertyListSerialization dataWithPropertyList:response
	    format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
	if (!data || capacity < sizeof(uint32_t) || data.length > capacity - sizeof(uint32_t)) {
		return 0;
	}
	uint32_t wire = htonl((uint32_t)data.length);
	memcpy(output, &wire, sizeof(wire));
	memcpy(output + sizeof(wire), data.bytes, data.length);
	return sizeof(wire) + data.length;
}

static size_t
reply_error(NSString *error, uint8_t *output, size_t capacity)
{
	return encode_frame(@{@"Error": error}, output, capacity);
}

static uint16_t
le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static BOOL
read_exact_at(int fd, off_t offset, uint8_t *buf, size_t len)
{
	size_t done = 0;
	while (done < len) {
		ssize_t n = pread(fd, buf + done, len - done, offset + (off_t)done);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return NO;
		done += (size_t)n;
	}
	return YES;
}

static BOOL
write_exact(int fd, const uint8_t *buf, size_t len)
{
	size_t done = 0;
	while (done < len) {
		ssize_t n = write(fd, buf + done, len - done);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return NO;
		done += (size_t)n;
	}
	return YES;
}

static BOOL
safe_relative_path(NSString *rel)
{
	if (!rel || rel.length == 0 || rel.length > 512) return NO;
	if ([rel hasPrefix:@"/"]) return NO;
	NSArray<NSString *> *parts = [rel componentsSeparatedByString:@"/"];
	for (NSString *part in parts) {
		if (part.length == 0 || [part isEqualToString:@"."] || [part isEqualToString:@".."]) {
			return NO;
		}
	}
	return YES;
}

static BOOL
ensure_parent_dirs(const char *full_path)
{
	char buf[PATH_MAX];
	if (strlcpy(buf, full_path, sizeof(buf)) >= sizeof(buf)) return NO;
	char *slash = strrchr(buf, '/');
	if (!slash) return YES;
	*slash = '\0';
	for (char *p = buf + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			if (mkdir(buf, 0755) != 0 && errno != EEXIST) return NO;
			*p = '/';
		}
	}
	return mkdir(buf, 0755) == 0 || errno == EEXIST;
}

static BOOL
remove_tree(const char *path)
{
	struct stat st;
	if (lstat(path, &st) != 0) return errno == ENOENT;
	if (!S_ISDIR(st.st_mode)) return unlink(path) == 0;
	DIR *dir = opendir(path);
	if (!dir) return NO;
	struct dirent *ent;
	BOOL ok = YES;
	while ((ent = readdir(dir)) != NULL) {
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
		char child[PATH_MAX];
		if ((size_t)snprintf(child, sizeof(child), "%s/%s", path, ent->d_name) >= sizeof(child) ||
		    !remove_tree(child)) {
			ok = NO;
			break;
		}
	}
	closedir(dir);
	return ok && rmdir(path) == 0;
}

static BOOL
copy_zip_payload(int zip_fd, off_t data_off, uint32_t comp_size, uint32_t uncomp_size,
    uint16_t method, int out_fd, NSMutableData *symlink_buf)
{
	if (method != 0 && method != 8) return NO;
	uint8_t inbuf[65536], outbuf[65536];
	z_stream zs = {0};
	BOOL z_init = NO;
	if (method == 8) {
		if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return NO;
		z_init = YES;
	}
	uint32_t remaining = comp_size;
	off_t cursor = data_off;
	uint64_t produced = 0;
	BOOL ok = YES;
	while (remaining > 0 || (z_init && zs.avail_in > 0)) {
		if (zs.avail_in == 0 && remaining > 0) {
			size_t chunk = remaining < sizeof(inbuf) ? remaining : sizeof(inbuf);
			if (!read_exact_at(zip_fd, cursor, inbuf, chunk)) {
				ok = NO;
				break;
			}
			cursor += (off_t)chunk;
			remaining -= (uint32_t)chunk;
			if (!z_init) {
				produced += chunk;
				if (produced > uncomp_size) {
					ok = NO;
					break;
				}
				if (symlink_buf) {
					[symlink_buf appendBytes:inbuf length:chunk];
				} else if (!write_exact(out_fd, inbuf, chunk)) {
					ok = NO;
					break;
				}
				continue;
			}
			zs.next_in = inbuf;
			zs.avail_in = (uInt)chunk;
		}
		zs.next_out = outbuf;
		zs.avail_out = sizeof(outbuf);
		int zr = inflate(&zs, Z_NO_FLUSH);
		size_t have = sizeof(outbuf) - zs.avail_out;
		produced += have;
		if (have > 0) {
			if (produced > uncomp_size) {
				ok = NO;
				break;
			}
			if (symlink_buf) {
				[symlink_buf appendBytes:outbuf length:have];
			} else if (!write_exact(out_fd, outbuf, have)) {
				ok = NO;
				break;
			}
		}
		if (zr == Z_STREAM_END) break;
		if (zr != Z_OK && zr != Z_BUF_ERROR) {
			ok = NO;
			break;
		}
	}
	if (z_init) inflateEnd(&zs);
	return ok && produced == uncomp_size;
}

static NSString *
extract_ipa_payload(const char *ipa_path)
{
	int fd = open(ipa_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return nil;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 22) {
		close(fd);
		return nil;
	}
	size_t tail_len = (size_t)(st.st_size < 65557 ? st.st_size : 65557);
	uint8_t *tail = malloc(tail_len);
	if (!tail || !read_exact_at(fd, st.st_size - (off_t)tail_len, tail, tail_len)) {
		free(tail);
		close(fd);
		return nil;
	}
	ssize_t eocd = -1;
	for (ssize_t i = (ssize_t)tail_len - 22; i >= 0; i--) {
		if (le32(tail + i) == 0x06054b50u) {
			eocd = i;
			break;
		}
	}
	uint32_t cd_size = eocd >= 0 ? le32(tail + eocd + 12) : 0;
	uint32_t cd_off = eocd >= 0 ? le32(tail + eocd + 16) : 0;
	free(tail);
	if (eocd < 0 || cd_size == 0 || (off_t)cd_off + (off_t)cd_size > st.st_size || cd_size > 16u * 1024u * 1024u) {
		close(fd);
		return nil;
	}
	uint8_t *cd = malloc(cd_size);
	if (!cd || !read_exact_at(fd, (off_t)cd_off, cd, cd_size)) {
		free(cd);
		close(fd);
		return nil;
	}

	NSString *app_bundle = nil;
	NSString *app_dest = nil;
	BOOL ok = YES;
	size_t pos = 0;
	while (pos + 46 <= cd_size) {
		if (le32(cd + pos) != 0x02014b50u) {
			ok = NO;
			break;
		}
		uint16_t method = le16(cd + pos + 10);
		uint32_t comp_size = le32(cd + pos + 20);
		uint32_t uncomp_size = le32(cd + pos + 24);
		uint16_t name_len = le16(cd + pos + 28);
		uint16_t extra_len = le16(cd + pos + 30);
		uint16_t comment_len = le16(cd + pos + 32);
		uint32_t ext_attrs = le32(cd + pos + 38);
		uint32_t local_off = le32(cd + pos + 42);
		if (pos + 46 + name_len + extra_len + comment_len > cd_size) {
			ok = NO;
			break;
		}
		NSString *entry = [[NSString alloc] initWithBytes:cd + pos + 46 length:name_len encoding:NSUTF8StringEncoding];
		pos += 46 + name_len + extra_len + comment_len;
		if (!entry) {
			ok = NO;
			break;
		}
		if (![entry hasPrefix:@"Payload/"]) continue;
		NSString *rest = [entry substringFromIndex:8];
		BOOL is_dir = [rest hasSuffix:@"/"];
		if (is_dir) rest = [rest substringToIndex:rest.length - 1];
		if (rest.length == 0) continue;
		NSRange first_slash = [rest rangeOfString:@"/"];
		NSString *bundle = first_slash.location == NSNotFound ? rest : [rest substringToIndex:first_slash.location];
		if (![bundle hasSuffix:@".app"] || !safe_relative_path(rest)) {
			ok = NO;
			break;
		}
		if (!app_bundle) {
			app_bundle = bundle;
			app_dest = [NSString stringWithFormat:@"%s/%@", APPS_INSTALL_ROOT, app_bundle];
			remove_tree(app_dest.fileSystemRepresentation);
			mkdir(APPS_INSTALL_ROOT, 0755);
		} else if (![app_bundle isEqualToString:bundle]) {
			ok = NO;
			break;
		}
		NSString *out_path = [NSString stringWithFormat:@"%s/%@", APPS_INSTALL_ROOT, rest];
		const char *cpath = out_path.fileSystemRepresentation;
		if (is_dir) {
			if (!ensure_parent_dirs(cpath) || (mkdir(cpath, 0755) != 0 && errno != EEXIST)) {
				ok = NO;
				break;
			}
			continue;
		}
		if (uncomp_size > 512u * 1024u * 1024u || (off_t)local_off + 30 > st.st_size) {
			ok = NO;
			break;
		}
		uint8_t lfh[30];
		if (!read_exact_at(fd, (off_t)local_off, lfh, sizeof(lfh)) || le32(lfh) != 0x04034b50u) {
			ok = NO;
			break;
		}
		off_t data_off = (off_t)local_off + 30 + le16(lfh + 26) + le16(lfh + 28);
		if (data_off + (off_t)comp_size > st.st_size || !ensure_parent_dirs(cpath)) {
			ok = NO;
			break;
		}
		mode_t unix_mode = (mode_t)((ext_attrs >> 16) & 0xffffu);
		if (S_ISLNK(unix_mode)) {
			NSMutableData *target = [NSMutableData data];
			if (!copy_zip_payload(fd, data_off, comp_size, uncomp_size, method, -1, target) ||
			    target.length == 0 || target.length >= PATH_MAX) {
				ok = NO;
				break;
			}
			NSString *target_str = [[NSString alloc] initWithData:target encoding:NSUTF8StringEncoding];
			if (!target_str || [target_str hasPrefix:@"/"] || [target_str containsString:@".."] ||
			    symlink(target_str.UTF8String, cpath) != 0) {
				ok = NO;
				break;
			}
			continue;
		}
		mode_t fmode = (unix_mode & 0111u) ? 0755 : 0644;
		int out_fd = open(cpath, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, fmode);
		if (out_fd < 0) {
			ok = NO;
			break;
		}
		ok = copy_zip_payload(fd, data_off, comp_size, uncomp_size, method, out_fd, nil);
		fchmod(out_fd, fmode);
		close(out_fd);
		if (!ok) break;
	}
	free(cd);
	close(fd);
	if (!ok || !app_dest) {
		if (app_dest) remove_tree(app_dest.fileSystemRepresentation);
		return nil;
	}
	return app_dest;
}

static BOOL
run_tool(const char *path, char *const argv[], NSData **captured_stdout)
{
	int pipefd[2] = {-1, -1};
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	if (captured_stdout) {
		if (pipe(pipefd) != 0) {
			posix_spawn_file_actions_destroy(&actions);
			return NO;
		}
		posix_spawn_file_actions_addclose(&actions, pipefd[0]);
		posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
		posix_spawn_file_actions_addclose(&actions, pipefd[1]);
	}
	pid_t pid = 0;
	int rc = posix_spawn(&pid, path, &actions, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	if (captured_stdout) close(pipefd[1]);
	if (rc != 0) {
		if (pipefd[0] >= 0) close(pipefd[0]);
		return NO;
	}
	if (captured_stdout) {
		NSMutableData *buf = [NSMutableData data];
		uint8_t tmp[4096];
		for (;;) {
			ssize_t n = read(pipefd[0], tmp, sizeof(tmp));
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			[buf appendBytes:tmp length:(size_t)n];
		}
		close(pipefd[0]);
		*captured_stdout = buf;
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static BOOL
sign_and_register_app(NSString *app_path)
{
	const char *capp = app_path.fileSystemRepresentation;
	NSDictionary *info = [[NSBundle bundleWithPath:app_path] infoDictionary];
	NSString *exec_name = bounded_string(info[@"CFBundleExecutable"], 256);
	if (!exec_name) return NO;
	NSString *exec_path = [app_path stringByAppendingPathComponent:exec_name];
	chmod(exec_path.fileSystemRepresentation, 0755);

	NSData *ent_out = nil;
	char *e_argv[] = { (char *)LDID_PATH, (char *)"-e", (char *)exec_path.fileSystemRepresentation, NULL };
	(void)run_tool(LDID_PATH, e_argv, &ent_out);
	NSString *ent_str = ent_out ? [[NSString alloc] initWithData:ent_out encoding:NSUTF8StringEncoding] : nil;
	BOOL has_ent = ent_str && [ent_str containsString:@"<key>"];

	BOOL signed_ok = NO;
	if (has_ent) {
		char *s_argv[] = { (char *)LDID_PATH, (char *)"-s", (char *)capp, NULL };
		signed_ok = run_tool(LDID_PATH, s_argv, NULL);
	} else {
		const char *min_path = "/private/var/tmp/hakios-min-ent.plist";
		const char *min_xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
		    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
		    "<plist version=\"1.0\"><dict/></plist>\n";
		int mfd = open(min_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (mfd >= 0) {
			(void)write_exact(mfd, (const uint8_t *)min_xml, strlen(min_xml));
			close(mfd);
		}
		char *s_argv[] = { (char *)LDID_PATH, (char *)"-S/private/var/tmp/hakios-min-ent.plist", (char *)capp, NULL };
		signed_ok = run_tool(LDID_PATH, s_argv, NULL);
	}
	if (!signed_ok) return NO;
	char *ui_argv[] = { (char *)UICACHE_PATH, (char *)"-p", (char *)capp, NULL };
	return run_tool(UICACHE_PATH, ui_argv, NULL);
}

static void
chmod_tree_readable(const char *path)
{
	struct stat st;
	if (lstat(path, &st) != 0) return;
	if (S_ISDIR(st.st_mode)) {
		chmod(path, 0755);
		DIR *dir = opendir(path);
		if (!dir) return;
		struct dirent *ent;
		while ((ent = readdir(dir)) != NULL) {
			if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
			char child[PATH_MAX];
			if ((size_t)snprintf(child, sizeof(child), "%s/%s", path, ent->d_name) < sizeof(child)) {
				chmod_tree_readable(child);
			}
		}
		closedir(dir);
	} else if (S_ISREG(st.st_mode)) {
		chmod(path, (st.st_mode & 0111) ? 0755 : 0644);
	}
}

static NSString *
stage_app_directory(NSString *staged)
{
	NSFileManager *fm = [NSFileManager defaultManager];
	NSString *source = nil;
	NSString *bundle = nil;
	NSString *direct_info = [staged stringByAppendingPathComponent:@"Info.plist"];
	if ([fm fileExistsAtPath:direct_info]) {
		source = staged;
		NSString *tail = staged.lastPathComponent;
		if ([tail hasSuffix:@".app"]) {
			bundle = tail;
		} else {
			NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:direct_info];
			NSString *exec_name = bounded_string(info[@"CFBundleExecutable"], 240);
			bundle = exec_name ? [exec_name stringByAppendingString:@".app"] : nil;
		}
	} else {
		NSString *payload = [staged stringByAppendingPathComponent:@"Payload"];
		for (NSString *entry in [fm contentsOfDirectoryAtPath:payload error:nil]) {
			if ([entry hasSuffix:@".app"]) {
				source = [payload stringByAppendingPathComponent:entry];
				bundle = entry;
				break;
			}
		}
	}
	if (!source || !bundle || !safe_relative_path(bundle)) {
		remove_tree(staged.fileSystemRepresentation);
		return nil;
	}
	NSString *app_dest = [NSString stringWithFormat:@"%s/%@", APPS_INSTALL_ROOT, bundle];
	remove_tree(app_dest.fileSystemRepresentation);
	mkdir(APPS_INSTALL_ROOT, 0755);
	BOOL moved = rename(source.fileSystemRepresentation, app_dest.fileSystemRepresentation) == 0;
	if (!moved || ![source isEqualToString:staged]) remove_tree(staged.fileSystemRepresentation);
	if (!moved) {
		remove_tree(app_dest.fileSystemRepresentation);
		return nil;
	}
	chmod_tree_readable(app_dest.fileSystemRepresentation);
	return app_dest;
}

static size_t
install_reply(NSDictionary *request, uint8_t *output, size_t capacity)
{
	NSString *pkg = bounded_string(request[@"PackagePath"], 512);
	if (!pkg) return reply_error(@"InvalidArgument", output, capacity);
	NSString *rel = pkg;
	while ([rel hasPrefix:@"/"]) rel = [rel substringFromIndex:1];
	if (!safe_relative_path(rel)) return reply_error(@"InvalidArgument", output, capacity);
	NSString *staged = [NSString stringWithFormat:@"%s/%@", AFC_STAGING_ROOT, rel];
	const char *cstaged = staged.fileSystemRepresentation;

	struct stat st;
	if (lstat(cstaged, &st) != 0) {
		NSString *media_staged = [NSString stringWithFormat:@"/private/var/mobile/Media/%@", rel];
		if (lstat(media_staged.fileSystemRepresentation, &st) == 0) {
			staged = media_staged;
			cstaged = staged.fileSystemRepresentation;
		}
	}
	NSString *app_path = nil;
	if (lstat(cstaged, &st) == 0 && S_ISDIR(st.st_mode)) {
		app_path = stage_app_directory(staged);
	} else {
		app_path = extract_ipa_payload(cstaged);
		unlink(cstaged);
	}
	if (!app_path) return reply_error(@"PackageExtractionFailed", output, capacity);

	if (!sign_and_register_app(app_path)) {
		remove_tree(app_path.fileSystemRepresentation);
		return reply_error(@"ApplicationVerificationFailed", output, capacity);
	}
	size_t step = encode_frame(@{@"Status": @"InstallingApplication", @"PercentComplete": @50}, output, capacity);
	if (step) {
		size_t done = encode_frame(@{@"Status": @"Complete"}, output + step, capacity - step);
		if (done) return step + done;
	}
	return reply_error(@"APIInternalError", output, capacity);
}

static BOOL
is_jb_app_path(NSString *path)
{
	return path && ([path hasPrefix:@APPS_INSTALL_ROOT "/"] ||
	    [path hasPrefix:@"/private" APPS_INSTALL_ROOT "/"]);
}

static size_t
uninstall_reply(NSDictionary *request, uint8_t *output, size_t capacity)
{
	NSString *bundle_id = bounded_string(request[@"ApplicationIdentifier"], 256);
	if (!bundle_id) return reply_error(@"InvalidArgument", output, capacity);
	NSString *found_path = nil;
	for (LSApplicationProxy *app in installed_applications()) {
		if ([bundle_id isEqualToString:bounded_string([app applicationIdentifier], 256)]) {
			NSURL *url = [app bundleURL];
			if (url.isFileURL && is_jb_app_path(url.path)) {
				found_path = url.path;
			}
			break;
		}
	}
	if (!found_path) return reply_error(@"UnknownApplication", output, capacity);
	const char *cpath = found_path.fileSystemRepresentation;
	char *ui_argv[] = { (char *)UICACHE_PATH, (char *)"-u", (char *)cpath, NULL };
	(void)run_tool(UICACHE_PATH, ui_argv, NULL);
	if (!remove_tree(cpath)) return reply_error(@"UninstallFailed", output, capacity);
	size_t step = encode_frame(@{@"Status": @"RemovingApplication", @"PercentComplete": @50}, output, capacity);
	if (step) {
		size_t done = encode_frame(@{@"Status": @"Complete"}, output + step, capacity - step);
		if (done) return step + done;
	}
	return reply_error(@"UninstallFailed", output, capacity);
}

static size_t
inventory_reply(NSDictionary *request, uint8_t *output, size_t capacity)
{
	NSString *command = bounded_string(request[@"Command"], 32);
	if ([command isEqualToString:@"Install"] || [command isEqualToString:@"Upgrade"]) {
		return install_reply(request, output, capacity);
	}
	if ([command isEqualToString:@"Uninstall"]) {
		return uninstall_reply(request, output, capacity);
	}
	BOOL browse = [command isEqualToString:@"Browse"];
	if (!browse && ![command isEqualToString:@"Lookup"]) {
		return reply_error(command ? @"PermissionDenied" : @"InvalidArgument", output, capacity);
	}
	id options = request[@"ClientOptions"];
	if (options && ![options isKindOfClass:NSDictionary.class]) {
		return reply_error(@"InvalidArgument", output, capacity);
	}
	NSString *type_filter = options[@"ApplicationType"];
	NSArray *attributes = options[@"ReturnAttributes"];
	NSArray *identifiers = options[@"BundleIDs"];
	if ((type_filter && !bounded_string(type_filter, 32)) ||
	    (attributes && !is_string_array(attributes, 128)) ||
	    (identifiers && !is_string_array(identifiers, 512))) {
		return reply_error(@"InvalidArgument", output, capacity);
	}

	NSArray<LSApplicationProxy *> *apps = installed_applications();
	if (![apps isKindOfClass:NSArray.class]) return reply_error(@"LookupFailed", output, capacity);

	NSMutableDictionary<NSString *, NSDictionary *> *records = [NSMutableDictionary dictionary];
	NSSet *wanted = identifiers ? [NSSet setWithArray:identifiers] : nil;
	for (LSApplicationProxy *app in apps) {
		NSString *identifier = bounded_string([app applicationIdentifier], 256);
		if (!identifier || (wanted && ![wanted containsObject:identifier])) continue;
		NSString *type = [app respondsToSelector:@selector(applicationType)] ?
		    bounded_string([app applicationType], 32) : nil;
		NSURL *url = [app bundleURL];
		if (url.isFileURL && is_jb_app_path(url.path)) type = @"User";
		if (type_filter && ![type_filter isEqualToString:@"Any"] && ![type_filter isEqualToString:type]) continue;
		NSDictionary *record = app_record(app, identifier, type, attributes);
		if (record) records[identifier] = record;
	}
	if (!browse) {
		size_t length = encode_frame(@{@"Status": @"Complete", @"LookupResult": records}, output, capacity);
		return length ? length : reply_error(@"LookupFailed", output, capacity);
	}

	NSArray *keys = [[records allKeys] sortedArrayUsingSelector:@selector(compare:)];
	NSMutableArray *result = [NSMutableArray arrayWithCapacity:keys.count];
	for (NSString *key in keys) [result addObject:records[key]];
	size_t batch = encode_frame(@{@"Status": @"BrowsingApplications", @"Total": @(result.count),
	    @"CurrentIndex": @0, @"CurrentAmount": @(result.count), @"CurrentList": result}, output, capacity);
	if (batch) {
		size_t end = encode_frame(@{@"Status": @"Complete"}, output + batch, capacity - batch);
		if (end) return batch + end;
	}
	return reply_error(@"LookupFailed", output, capacity);
}

size_t
installation_inventory_reply(CFDictionaryRef request, uint8_t *output, size_t capacity)
{
	@autoreleasepool {
		@try {
			return inventory_reply((__bridge NSDictionary *)request, output, capacity);
		} @catch (NSException *exception) {
			(void)exception;
			return reply_error(@"LookupFailed", output, capacity);
		}
	}
}

bool
installation_app_container(const char *bundle_id, bool documents_only, char *out_path, size_t out_size)
{
	if (!bundle_id || !bundle_id[0] || !out_path || out_size < 2) return false;
	@autoreleasepool {
		@try {
			NSString *target = [NSString stringWithUTF8String:bundle_id];
			if (!target) return false;
			for (LSApplicationProxy *app in installed_applications()) {
				if (![app respondsToSelector:@selector(applicationIdentifier)]) continue;
				NSString *identifier = app.applicationIdentifier;
				if (!identifier || ![identifier isEqualToString:target]) continue;
				if (![app respondsToSelector:@selector(dataContainerURL)]) return false;
				NSURL *url = app.dataContainerURL;
				if (!url || !url.isFileURL) return false;
				NSString *path = url.path;
				if (documents_only) {
					path = [path stringByAppendingPathComponent:@"Documents"];
					mkdir(path.fileSystemRepresentation, 0755);
				}
				const char *cpath = path.fileSystemRepresentation;
				if (!cpath || strlen(cpath) >= out_size) return false;
				strlcpy(out_path, cpath, out_size);
				return true;
			}
		} @catch (NSException *exception) {
			(void)exception;
		}
	}
	return false;
}
