// Report carrier-bundle paths and the internet APN on devonn, without subscriber identifiers.
#import <Foundation/Foundation.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#include <grp.h>
#include <dlfcn.h>

static void profile(NSString *path) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:path];
    for (NSDictionary *row in d[@"apns"]) {
        if ([row isKindOfClass:NSDictionary.class] && ([row[@"type-mask"] unsignedLongLongValue] & 1)) {
            printf("  internet APN %s\n", [row[@"apn"] UTF8String] ?: "(empty)");
        }
    }
}

static void inspect(NSString *path) {
    struct stat s;
    if (lstat(path.fileSystemRepresentation, &s)) {
        printf("%s: %s\n", path.fileSystemRepresentation, strerror(errno));
        return;
    }
    printf("%s: uid %u gid %u mode %04o", path.fileSystemRepresentation,
        s.st_uid, s.st_gid, s.st_mode & 07777);
    if (S_ISDIR(s.st_mode)) printf(" writable=%s", access(path.fileSystemRepresentation, W_OK) == 0 ? "yes" : "no");
    if (S_ISLNK(s.st_mode)) {
        char target[1024];
        ssize_t size = readlink(path.fileSystemRepresentation, target, sizeof(target));
        if (size >= 0) printf(" -> %.*s", (int)size, target);
        if (stat(path.fileSystemRepresentation, &s)) printf(" (unresolved: %s)", strerror(errno));
    }
    putchar('\n');
    if ([path hasSuffix:@".plist"]) profile(path);
}

int main(int argc, char **argv) {
    // Drop to the named service account before starting Foundation. A fresh
    // process avoids retaining the parent account's cached directory lookups.
    if (argc >= 2 && (!strcmp(argv[1], "mobile") || !strcmp(argv[1], "_wireless"))) {
        struct passwd *pw = getpwnam(argv[1]);
        if (!pw || !pw->pw_uid) return 2;
        gid_t gid = pw->pw_gid;
        uid_t uid = pw->pw_uid;
        if (setgroups(1, &gid) || setgid(gid) || setuid(uid)) { perror("drop privileges"); return 1; }
        unsetenv("HOME");
        if (argc == 3 && !strcmp(argv[2], "empty-at-launch")) {
            setenv("CFFIXED_USER_HOME", "", 1);
        } else {
            unsetenv("CFFIXED_USER_HOME");
        }
        execl(argv[0], argv[0], argc == 3 ? argv[2] : "lookup", (char *)NULL);
        perror("launch account probe");
        return 1;
    }
    printf("running as uid %u gid %u; HOME=%s CFFIXED_USER_HOME=%s\n", getuid(), getgid(),
        getenv("HOME") ?: "(unset)", getenv("CFFIXED_USER_HOME") ?: "(unset)");
    if (argc == 2 && !strcmp(argv[1], "without-override")) {
        unsetenv("CFFIXED_USER_HOME");
        puts("removed named-home override from this diagnostic process");
    }
    @autoreleasepool {
        NSString *stock = @"/System/Library/Carrier Bundles/iPhone/23203";
        inspect(stock);
        profile([stock stringByAppendingPathComponent:@"overrides_D20_D21_D22.plist"]);
        CFURLRef (*copyHome)(CFStringRef) = dlsym(RTLD_DEFAULT, "CFCopyHomeDirectoryURLForUser");
        if (!copyHome) fprintf(stderr, "CoreFoundation named-home lookup unavailable\n");
        for (NSString *account in @[@"mobile", @"_wireless", @"root"]) {
            NSURL *url = copyHome ? CFBridgingRelease(copyHome((__bridge CFStringRef)account)) : nil;
            printf("CF home %s = %s\n", account.UTF8String, url.path.fileSystemRepresentation ?: "(none)");
            struct passwd *pw = getpwnam(account.UTF8String);
            if (pw) printf("passwd %s uid %u home %s\n", account.UTF8String, pw->pw_uid, pw->pw_dir);
            NSString *home = NSHomeDirectoryForUser(account);
            printf("account %s resolves to %s\n", account.UTF8String, home.fileSystemRepresentation ?: "(none)");
        }
        for (NSString *dir in @[@"/private/var/mobile/Library", @"/private/var/wireless/Library",
                               @"/private/var/root/Library"]) {
            inspect(dir);
            inspect([dir stringByAppendingPathComponent:@"Carrier Bundles"]);
            NSString *links = [dir stringByAppendingPathComponent:@"Carrier Bundles/BundleLinks"];
            inspect(links);
            for (NSString *link in @[@"CarrierDefault.bundle", @"Carrier1Bundle.bundle", @"Operator1Bundle.bundle"]) {
                inspect([links stringByAppendingPathComponent:link]);
            }
            for (NSString *file in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:NULL]) {
                if ([file hasPrefix:@"device+carrier+"] && [file hasSuffix:@".plist"]) {
                    inspect([dir stringByAppendingPathComponent:file]);
                }
            }
        }
        return 0;
    }
}
