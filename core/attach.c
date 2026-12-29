/* ImageIO and CoreGraphics are plain C libraries, so images stay out of the UI. */
#include "attach.h"
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_MAX (100u * 1024 * 1024)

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
/* Each image in its own square of the row; one alone keeps its shape. */
static CFDataRef encode(CGImageRef *images, size_t count, size_t w, size_t h) {
    CGRect all = CGRectMake(0, 0, (CGFloat)w, (CGFloat)h);
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef g = CGBitmapContextCreate(NULL, w, h, 8, 0, rgb, (uint32_t)kCGImageAlphaNoneSkipLast);
    CFMutableDataRef data = NULL;
    if (g) {
        CGContextSetRGBFillColor(g, 1, 1, 1, 1); /* transparency would turn black */
        CGContextFillRect(g, all);
        for (size_t i = 0; i < count; i++) {
            CGFloat cell = (CGFloat)w / (CGFloat)count, iw = (CGFloat)CGImageGetWidth(images[i]), ih = (CGFloat)CGImageGetHeight(images[i]);
            CGFloat room = count > 1 ? cell - 8 : cell, k = room / iw < (CGFloat)h / ih ? room / iw : (CGFloat)h / ih;
            CGContextDrawImage(g, CGRectMake(cell * (CGFloat)i + (cell - iw * k) / 2, ((CGFloat)h - ih * k) / 2, iw * k, ih * k), images[i]);
        }
        CGImageRef flat = CGBitmapContextCreateImage(g);
        data = CFDataCreateMutable(NULL, 0);
        CGImageDestinationRef dst = CGImageDestinationCreateWithData(data, CFSTR("public.jpeg"), 1, NULL);
        bool ok = false;
        if (dst && flat) {
            double q = 0.9;
            CFNumberRef quality = CFNumberCreate(NULL, kCFNumberDoubleType, &q);
            const void *qk[] = {kCGImageDestinationLossyCompressionQuality}, *qv[] = {quality};
            CFDictionaryRef props = CFDictionaryCreate(NULL, qk, qv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CGImageDestinationAddImage(dst, flat, props);
            ok = CGImageDestinationFinalize(dst);
            CFRelease(props);
            CFRelease(quality);
        }
        if (dst) CFRelease(dst);
        CGImageRelease(flat);
        CGContextRelease(g);
        if (!ok) { CFRelease(data); data = NULL; }
    }
    CGColorSpaceRelease(rgb);
    return data;
}
static void keep(attachment *out, CFDataRef jpeg) {
    out->kind = ATTACH_IMAGE;
    out->len = (size_t)CFDataGetLength(jpeg);
    out->data = memcpy(xrealloc(NULL, out->len), CFDataGetBytePtr(jpeg), out->len);
    CFRelease(jpeg);
}
static CFDataRef to_jpeg(CGImageSourceRef src) {
    CGImageRef small = decode(src, ATTACH_IMAGE_SIDE);
    if (!small) return NULL;
    CFDataRef data = encode(&small, 1, CGImageGetWidth(small), CGImageGetHeight(small));
    CGImageRelease(small);
    return data;
}
bool attach_beside(const attachment *left, const attachment *right, attachment *out) {
    const attachment *both[] = {left, right};
    CGImageRef images[2] = {NULL, NULL};
    for (size_t i = 0; i < 2; i++) {
        CFDataRef raw = CFDataCreateWithBytesNoCopy(NULL, (const UInt8 *)both[i]->data, (CFIndex)both[i]->len, kCFAllocatorNull);
        CGImageSourceRef src = CGImageSourceCreateWithData(raw, NULL);
        if (src) { images[i] = decode(src, ATTACH_IMAGE_SIDE / 2); CFRelease(src); }
        CFRelease(raw);
    }
    CFDataRef jpeg = images[0] && images[1] ? encode(images, 2, ATTACH_IMAGE_SIDE, ATTACH_IMAGE_SIDE / 2) : NULL;
    for (size_t i = 0; i < 2; i++) if (images[i]) CGImageRelease(images[i]);
    *out = (attachment){0};
    if (!jpeg) return false;
    keep(out, jpeg);
    out->name = xstrdup("comparison.jpg");
    return true;
}

/* macOS hands over file names with accents split from their letters. */
static char *composed(const char *name) {
    char *clean = utf8_clean(name, strlen(name));
    CFMutableStringRef s = CFStringCreateMutable(NULL, 0);
    CFStringAppendCString(s, clean, kCFStringEncodingUTF8);
    CFStringNormalize(s, kCFStringNormalizationFormC);
    CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    char *out = xcalloc(1, (size_t)max);
    if (CFStringGetCString(s, out, max, kCFStringEncodingUTF8)) free(clean);
    else { free(out); out = clean; }
    CFRelease(s);
    return out;
}

static char *slurp(const char *path, size_t *len, char *why) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    char *p = NULL;
    size_t got = 0;
    if (fd < 0 || fstat(fd, &st)) snprintf(why, 100, "not readable");
    else if (S_ISDIR(st.st_mode)) snprintf(why, 100, "folders cannot be attached, drop the single files");
    else if (!S_ISREG(st.st_mode)) snprintf(why, 100, "not a file");
    else if (st.st_size > FILE_MAX) snprintf(why, 100, "file too large");
    else {
        size_t size = (size_t)st.st_size;
        p = xrealloc(NULL, size + 1);
        while (got < size) {
            ssize_t n = read(fd, p + got, size - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        *len = got;
    }
    if (fd >= 0) close(fd);
    return p;
}

bool attach_load(const char *path, const void *data, size_t len, bool vision, attachment *out, char err[ERR_MAX]) {
    const char *slash = strrchr(path, '/'), *base = slash ? slash + 1 : path;
    char why[100] = "", *owned = NULL;
    bool ok = false;
    *out = (attachment){0};
    if (!data) data = owned = slurp(path, &len, why);
    if (!data) goto done;

    CFDataRef raw = CFDataCreateWithBytesNoCopy(NULL, data, (CFIndex)len, kCFAllocatorNull);
    CGImageSourceRef src = CGImageSourceCreateWithData(raw, NULL);
    /* PDFs are recognised by ImageIO too, but one page as a picture would mislead. */
    if (src && CGImageSourceGetCount(src) > 0 && !(len > 4 && !memcmp(data, "%PDF", 4))) {
        CFDataRef jpeg;
        if (!vision) snprintf(why, sizeof why, "the loaded model cannot see images");
        else if (!(jpeg = to_jpeg(src))) snprintf(why, sizeof why, "image not readable");
        else {
            keep(out, jpeg);
            ok = true;
        }
    } else {
        size_t i = 0, seq;
        const char *s = data;
        while (i < len && s[i] && (seq = utf8_seq(s + i, len - i))) i += seq;
        if (i < len) snprintf(why, sizeof why, "only images and text files are supported");
        else if (len > ATTACH_TEXT_MAX) snprintf(why, sizeof why, "too long: copy it into the project and ask to read it");
        else {
            out->kind = ATTACH_TEXT;
            out->len = len;
            out->data = utf8_clean(s, len);
            ok = true;
        }
    }
    if (src) CFRelease(src);
    CFRelease(raw);
done:
    free(owned);
    if (ok) {
        out->name = composed(base);
        for (char *c = out->name; *c; c++) if (*c == '\n' || *c == '\r' || *c == '`') *c = ' ';
    } else snprintf(err, ERR_MAX, "%s: %s", base, why);
    return ok;
}
void attach_free(attachment *a) { free(a->name); free(a->data); *a = (attachment){0}; }
