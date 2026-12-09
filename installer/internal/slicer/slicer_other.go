//go:build !windows

package slicer

import "errors"

func Run(work string, args ...string) (string, error) {
	return "", errors.New("mod unit migration requires 64-bit Windows")
}
