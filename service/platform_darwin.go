package main

/*
#cgo CFLAGS: -x objective-c -fobjc-arc
#cgo LDFLAGS: -framework Foundation
#import <Foundation/Foundation.h>
#include <stdlib.h>

// Move `path` to the Trash, as Finder does (Put Back works); an error's
// description when it can't.
static char *pd_trash(const char *path) {
	@autoreleasepool {
		NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
		NSError *error = nil;
		if ([[NSFileManager defaultManager] trashItemAtURL:url resultingItemURL:nil error:&error]) return NULL;
		const char *why = error.localizedDescription.UTF8String;
		return strdup(why ? why : "it couldn't be moved to the Trash");
	}
}
*/
import "C"

import (
	"errors"
	"os"
	"syscall"
	"unsafe"
)

// UF_HIDDEN: hidden in Finder (~/Library, for one).
const ufHidden = 0x8000

func hiddenFlag(info os.FileInfo) bool {
	stat, ok := info.Sys().(*syscall.Stat_t)
	return ok && stat.Flags&ufHidden != 0
}

func moveToTrash(path string) error {
	cpath := C.CString(path)
	defer C.free(unsafe.Pointer(cpath))
	if why := C.pd_trash(cpath); why != nil {
		defer C.free(unsafe.Pointer(why))
		return errors.New(C.GoString(why))
	}
	return nil
}
