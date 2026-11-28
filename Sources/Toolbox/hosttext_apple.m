/*
 * The host's readers of word-processor documents, for the Translation
 * Manager's host translators (hostxlat.c): Word 97 to 2004 ('W8BN'), Word
 * 2007 and later ('WXBN') and OpenDocument text ('ODT '), read by AppKit's
 * text system and written out as RTF, which Blue Box's own reader then
 * makes styled text.  (Not HTML: AppKit reads that through WebKit, on the
 * main thread only.)
 */
#ifdef __APPLE__
#import <AppKit/AppKit.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bbmem.h"

#if !__has_feature(objc_arc)
#error "hosttext_apple.m needs ARC"
#endif

static NSAttributedStringDocumentType doc_type(uint32_t format)
{
    switch (format) {
    case 0x5738424E: return NSDocFormatTextDocumentType;     /* W8BN */
    case 0x5758424E: return NSOfficeOpenXMLTextDocumentType; /* WXBN */
    case 0x4F445420: return NSOpenDocumentTextDocumentType;  /* ODT  */
    }
    return nil;
}

bool hosttext_can_read(uint32_t format) { return doc_type(format) != nil; }

bool hosttext_to_rtf(const uint8_t *data, size_t len, uint32_t format, uint8_t **rtf, size_t *rtf_len)
{
    *rtf = NULL;
    *rtf_len = 0;
    NSAttributedStringDocumentType type = doc_type(format);
    if (!type)
        return false;
    bool ok = false;
    @autoreleasepool {
        NSData *d = [NSData dataWithBytesNoCopy:(void *)data length:len freeWhenDone:NO];
        NSError *err = nil;
        NSAttributedString *s = [[NSAttributedString alloc] initWithData:d
                                                                 options:@{ NSDocumentTypeDocumentOption : type }
                                                      documentAttributes:nil
                                                                   error:&err];
        NSData *out = s ? [s dataFromRange:NSMakeRange(0, s.length)
                        documentAttributes:@{ NSDocumentTypeDocumentAttribute : NSRTFTextDocumentType }
                                     error:&err]
                        : nil;
        if (out.length) {
            *rtf = bb_host_malloc(out.length);
            if (*rtf) {
                memcpy(*rtf, out.bytes, out.length);
                *rtf_len = out.length;
                ok = true;
            }
        }
    }
    return ok;
}
#endif
