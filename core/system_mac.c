#ifdef __APPLE__
/* ImageIO and CoreGraphics are plain C libraries, so images stay out of the UI. */
#include "system.h"
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <ImageIO/ImageIO.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

double sys_time(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

int sys_gpu_load(void) {
    int load = -1;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &it)) return -1;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        CFDictionaryRef d = IORegistryEntryCreateCFProperty(o, CFSTR("PerformanceStatistics"), NULL, 0);
        if (d && CFGetTypeID(d) == CFDictionaryGetTypeID()) {
            CFNumberRef n = CFDictionaryGetValue(d, CFSTR("Device Utilization %"));
            int v;
            if (n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberIntType, &v) && v > load) load = v;
        }
        if (d) CFRelease(d);
    }
    IOObjectRelease(it);
    return load;
}
bool sys_usage(int pid, sys_use *u) {
    struct rusage_info_v2 r;
    mach_timebase_info_data_t tb;
    if (pid <= 0 || proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r)) return false;
    mach_timebase_info(&tb);
    *u = (sys_use){.cpu = (r.ri_user_time + r.ri_system_time) * tb.numer / tb.denom, .disk = r.ri_diskio_bytesread, .memory = (double)r.ri_phys_footprint};
    return true;
}

void sys_no_sigpipe(int fd) {
    int on = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on)) fcntl(fd, F_SETNOSIGPIPE, 1);
}
int sys_open(const char *path, int flags, mode_t mode) { return open(path, flags | O_NOFOLLOW_ANY, mode); }
int sys_spawn(pid_t *pid, const char *program, posix_spawn_file_actions_t *fa, posix_spawnattr_t *at, int flags, char *const argv[], char *const env[]) {
    posix_spawnattr_setflags(at, (short)(flags | POSIX_SPAWN_CLOEXEC_DEFAULT));
    return posix_spawn(pid, program, fa, at, argv, env);
}

/* ---- Images ---- */

static CGImageSourceRef source(const void *data, size_t len) {
    CFDataRef raw = CFDataCreateWithBytesNoCopy(NULL, data, (CFIndex)len, kCFAllocatorNull);
    CGImageSourceRef src = CGImageSourceCreateWithData(raw, NULL);
    CFRelease(raw);
    return src;
}
bool sys_is_image(const void *data, size_t len) {
    CGImageSourceRef src = source(data, len);
    bool ok = src && CGImageSourceGetCount(src) > 0;
    if (src) CFRelease(src);
    return ok;
}
static CGImageRef decode(CGImageSourceRef src, int side) {
    CFNumberRef max = CFNumberCreate(NULL, kCFNumberIntType, &side);
    const void *k[] = {kCGImageSourceCreateThumbnailFromImageAlways, kCGImageSourceCreateThumbnailWithTransform, kCGImageSourceThumbnailMaxPixelSize};
    const void *v[] = {kCFBooleanTrue, kCFBooleanTrue, max};
    CFDictionaryRef opt = CFDictionaryCreate(NULL, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CGImageRef small = CGImageSourceCreateThumbnailAtIndex(src, 0, opt); /* never enlarges */
    CFRelease(opt);
    CFRelease(max);
    return small;
}
static CFDataRef encode(CGImageRef image) {
    size_t w = CGImageGetWidth(image), h = CGImageGetHeight(image);
    CGRect all = CGRectMake(0, 0, (CGFloat)w, (CGFloat)h);
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef g = CGBitmapContextCreate(NULL, w, h, 8, 0, rgb, (uint32_t)kCGImageAlphaNoneSkipLast);
    CFMutableDataRef data = NULL;
    if (g) {
        CGContextSetRGBFillColor(g, 1, 1, 1, 1); /* transparency would turn black */
        CGContextFillRect(g, all);
        CGContextDrawImage(g, all, image);
        CGImageRef plain = CGBitmapContextCreateImage(g);
        data = CFDataCreateMutable(NULL, 0);
        CGImageDestinationRef dst = CGImageDestinationCreateWithData(data, CFSTR("public.jpeg"), 1, NULL);
        bool ok = false;
        if (dst && plain) {
            double q = 0.9;
            CFNumberRef quality = CFNumberCreate(NULL, kCFNumberDoubleType, &q);
            const void *qk[] = {kCGImageDestinationLossyCompressionQuality}, *qv[] = {quality};
            CFDictionaryRef props = CFDictionaryCreate(NULL, qk, qv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CGImageDestinationAddImage(dst, plain, props);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(props);
            CFRelease(quality);
        }
        if (dst) CFRelease(dst);
        CGImageRelease(plain);
        CGContextRelease(g);
        if (!ok) { CFRelease(data); data = NULL; }
    }
    CGColorSpaceRelease(rgb);
    return data;
}
char *sys_jpeg(const void *data, size_t len, int side, size_t *size) {
    CGImageSourceRef src = source(data, len);
    CGImageRef small = src ? decode(src, side) : NULL;
    CFDataRef jpeg = small ? encode(small) : NULL;
    char *out = NULL;
    if (jpeg) {
        *size = (size_t)CFDataGetLength(jpeg);
        out = memcpy(xrealloc(NULL, *size), CFDataGetBytePtr(jpeg), *size);
        CFRelease(jpeg);
    }
    CGImageRelease(small);
    if (src) CFRelease(src);
    return out;
}
/* macOS hands over file names with accents split from their letters. */
char *sys_composed(char *name) {
    CFMutableStringRef s = CFStringCreateMutable(NULL, 0);
    CFStringAppendCString(s, name, kCFStringEncodingUTF8);
    CFStringNormalize(s, kCFStringNormalizationFormC);
    CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    char *out = xcalloc(1, (size_t)max);
    if (CFStringGetCString(s, out, max, kCFStringEncodingUTF8)) free(name);
    else { free(out); out = name; }
    CFRelease(s);
    return out;
}
#endif
