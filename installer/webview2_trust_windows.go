package main

/*
#include <stdint.h>
unsigned long webview2_verify(const unsigned short *path, uintptr_t file);
*/
import "C"

import (
	"fmt"
	"syscall"
	"unsafe"
)

func verifyWebView2Publisher(path *uint16, file syscall.Handle) error {
	status := C.webview2_verify((*C.ushort)(unsafe.Pointer(path)), C.uintptr_t(file))
	if status != 0 {
		return fmt.Errorf("%w (0x%08x)", syscall.Errno(status), uint32(status))
	}
	return nil
}
