package main

/*
#cgo LDFLAGS: -framework Security -framework CoreFoundation
#include <Security/Security.h>
#include <stdlib.h>
#include <string.h>

static CFDictionaryRef pd_query(const char *service, const char *account, int withData) {
	CFStringRef s = CFStringCreateWithCString(NULL, service, kCFStringEncodingUTF8);
	CFStringRef a = CFStringCreateWithCString(NULL, account, kCFStringEncodingUTF8);
	const void *keys[] = {kSecClass, kSecAttrService, kSecAttrAccount, kSecReturnData, kSecMatchLimit};
	const void *values[] = {kSecClassGenericPassword, s, a, kCFBooleanTrue, kSecMatchLimitOne};
	CFDictionaryRef query = CFDictionaryCreate(NULL, keys, values, withData ? 5 : 3,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFRelease(s);
	CFRelease(a);
	return query;
}

static OSStatus pd_get(const char *service, const char *account, void **data, long *length) {
	CFDictionaryRef query = pd_query(service, account, 1);
	CFTypeRef result = NULL;
	OSStatus status = SecItemCopyMatching(query, &result);
	CFRelease(query);
	if (status != errSecSuccess) return status;
	CFDataRef bytes = (CFDataRef)result;
	*length = CFDataGetLength(bytes);
	*data = malloc(*length > 0 ? *length : 1);
	memcpy(*data, CFDataGetBytePtr(bytes), *length);
	CFRelease(result);
	return errSecSuccess;
}

static OSStatus pd_set(const char *service, const char *account, const void *data, long length) {
	CFDataRef bytes = CFDataCreate(NULL, data, length);
	CFDictionaryRef query = pd_query(service, account, 0);
	const void *keys[] = {kSecValueData};
	const void *values[] = {bytes};
	CFDictionaryRef change = CFDictionaryCreate(NULL, keys, values, 1,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	OSStatus status = SecItemUpdate(query, change);
	CFRelease(change);
	if (status == errSecItemNotFound) {
		CFMutableDictionaryRef item = CFDictionaryCreateMutableCopy(NULL, 0, query);
		CFDictionarySetValue(item, kSecValueData, bytes);
		status = SecItemAdd(item, NULL);
		CFRelease(item);
	}
	CFRelease(query);
	CFRelease(bytes);
	return status;
}

static OSStatus pd_delete(const char *service, const char *account) {
	CFDictionaryRef query = pd_query(service, account, 0);
	OSStatus status = SecItemDelete(query);
	CFRelease(query);
	return status;
}
*/
import "C"

import (
	"fmt"
	"unsafe"
)

// The Keychain entry (service, account) as text; ok false when there is
// none. Read in this process: the entry trusts the program that made it,
// which macOS knows by its signature (the same for every build of the
// service), so nothing is asked.
func keychainGet(service, account string) (string, bool, error) {
	cs, ca := C.CString(service), C.CString(account)
	defer C.free(unsafe.Pointer(cs))
	defer C.free(unsafe.Pointer(ca))
	var data unsafe.Pointer
	var length C.long
	status := C.pd_get(cs, ca, &data, &length)
	if status == C.errSecItemNotFound {
		return "", false, nil
	}
	if status != C.errSecSuccess {
		return "", false, fmt.Errorf("keychain: reading failed (%d)", int(status))
	}
	defer C.free(data)
	return C.GoStringN((*C.char)(data), C.int(length)), true, nil
}

func keychainSet(service, account, value string) error {
	cs, ca := C.CString(service), C.CString(account)
	defer C.free(unsafe.Pointer(cs))
	defer C.free(unsafe.Pointer(ca))
	bytes := C.CBytes([]byte(value))
	defer C.free(bytes)
	if status := C.pd_set(cs, ca, bytes, C.long(len(value))); status != C.errSecSuccess {
		return fmt.Errorf("keychain: writing failed (%d)", int(status))
	}
	return nil
}

func keychainDelete(service, account string) error {
	cs, ca := C.CString(service), C.CString(account)
	defer C.free(unsafe.Pointer(cs))
	defer C.free(unsafe.Pointer(ca))
	status := C.pd_delete(cs, ca)
	if status != C.errSecSuccess && status != C.errSecItemNotFound {
		return fmt.Errorf("keychain: deleting failed (%d)", int(status))
	}
	return nil
}
