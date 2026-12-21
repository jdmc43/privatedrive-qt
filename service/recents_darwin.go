package main

/*
#cgo CFLAGS: -x objective-c -fobjc-arc
#cgo LDFLAGS: -framework Foundation
#import <Foundation/Foundation.h>
#include <stdlib.h>

// Remove from Finder's Recent Folders every folder under one of `roots`
// (count `n`): Finder records the folders it showed from a mounted drive.
static int pd_forget_recents(const char **roots, int n) {
	@autoreleasepool {
		CFStringRef key = CFSTR("FXRecentFolders"), finder = CFSTR("com.apple.finder");
		CFPropertyListRef value = CFPreferencesCopyAppValue(key, finder);
		if (!value) return 0;
		NSArray *list = CFBridgingRelease(value);
		if (![list isKindOfClass:[NSArray class]]) return 0;
		NSMutableArray *kept = [NSMutableArray array];
		int removed = 0;
		for (id entry in list) {
			NSString *path = nil;
			if ([entry isKindOfClass:[NSDictionary class]]) {
				NSData *bookmark = entry[@"file-bookmark"];
				if ([bookmark isKindOfClass:[NSData class]]) {
					NSDictionary *values = [NSURL resourceValuesForKeys:@[NSURLPathKey] fromBookmarkData:bookmark];
					path = values[NSURLPathKey];
				}
			}
			BOOL under = NO;
			for (int i = 0; path && i < n; i++) {
				NSString *root = [NSString stringWithUTF8String:roots[i]];
				if ([path isEqualToString:root] || [path hasPrefix:[root stringByAppendingString:@"/"]]) under = YES;
			}
			if (under) removed++;
			else [kept addObject:entry];
		}
		if (removed > 0) {
			CFPreferencesSetAppValue(key, (__bridge CFPropertyListRef)kept, finder);
			CFPreferencesAppSynchronize(finder);
		}
		return removed;
	}
}
*/
import "C"

import "unsafe"

func forgetFinderRecents(root string) {
	roots := spellings(root)
	cRoots := make([]*C.char, len(roots))
	for i, r := range roots {
		cRoots[i] = C.CString(r)
		defer C.free(unsafe.Pointer(cRoots[i]))
	}
	if removed := C.pd_forget_recents(&cRoots[0], C.int(len(roots))); removed > 0 {
		logf(info, "removed %d mounted-drive folders from Finder's Recent Folders", int(removed))
	}
}
