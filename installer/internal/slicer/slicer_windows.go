//go:build windows && amd64 && cgo

package slicer

/*
#cgo LDFLAGS: -static -lbcrypt -lshell32 -lole32 -luuid -lgdi32 -lwindowscodecs
#include <stdlib.h>
#include "../../../src/migrator/unit_slicer.h"
*/
import "C"

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"unsafe"
)

// Run resolves the slicer's relative paths against work and returns its combined output.
func Run(work string, args ...string) (string, error) {
	work, err := filepath.Abs(work)
	if err != nil {
		return "", err
	}
	if strings.IndexByte(work, 0) >= 0 {
		return "", errors.New("NUL in migrator work directory")
	}
	dir := C.CString(work)
	defer C.free(unsafe.Pointer(dir))

	argv := make([]*C.char, len(args)+1)
	for i, arg := range args {
		if strings.IndexByte(arg, 0) >= 0 {
			return "", errors.New("NUL in migrator argument")
		}
		argv[i+1] = C.CString(arg)
		defer C.free(unsafe.Pointer(argv[i+1]))
	}
	reader, writer, err := os.Pipe()
	if err != nil {
		return "", err
	}
	// The slicer can fill the pipe while reporting large closures. Drain it
	// concurrently, the same way a caller consumed the CLI's combined streams.
	var output []byte
	var readErr error
	done := make(chan struct{})
	go func() {
		output, readErr = io.ReadAll(reader)
		reader.Close()
		close(done)
	}()
	status := C.sh_unit_run(dir, C.int(len(argv)), &argv[0], C.uintptr_t(writer.Fd()))
	writer.Close()
	<-done
	if readErr != nil {
		return string(output), readErr
	}
	if status != 0 {
		return string(output), fmt.Errorf("mod unit slicer exited with status %d", status)
	}
	return string(output), nil
}
