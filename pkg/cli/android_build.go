// SPDX-License-Identifier: GPL-2.0-or-later

package cli

import (
	"bytes"
	"context"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
)

func resolveAndroidTool(explicit string, candidates ...string) (string, error) {
	if explicit != "" {
		if _, err := os.Stat(explicit); err == nil {
			return explicit, nil
		}
		if p, err := exec.LookPath(explicit); err == nil {
			return p, nil
		}
		return "", fmt.Errorf("tool %q not found", explicit)
	}
	for _, c := range candidates {
		if p, err := exec.LookPath(c); err == nil {
			return p, nil
		}
	}
	return "", fmt.Errorf("none of %v found in PATH (pass -as / -ld explicitly)", candidates)
}

// assembleAndLinkAndroid assembles every emitted ARM64 ELF .s file in parallel using GNU as
// (or llvm-mc) and links them into a position-independent shared library (libps4_game.so) with
// zero text relocations for Android dlopen().
func assembleAndLinkAndroid(
	ctx context.Context,
	asmFiles []string,
	outDir string,
	asPath string,
	ldPath string,
	runtimeLib string,
	numWorkers int,
	keepAsm bool,
	progress func(done, total int64),
) (string, error) {
	asBin, err := resolveAndroidTool(asPath, "aarch64-linux-android-as", "aarch64-linux-gnu-as", "as")
	if err != nil {
		return "", fmt.Errorf("ARM64 assembler unavailable: %w", err)
	}
	ldBin, err := resolveAndroidTool(ldPath, "ld.lld", "aarch64-linux-android-ld", "aarch64-linux-gnu-ld", "ld")
	if err != nil {
		return "", fmt.Errorf("ARM64 linker unavailable: %w", err)
	}

	if numWorkers <= 0 {
		numWorkers = runtime.NumCPU()
	}
	if numWorkers > len(asmFiles) && len(asmFiles) > 0 {
		numWorkers = len(asmFiles)
	}

	objFiles := make([]string, len(asmFiles))
	errs := make([]error, len(asmFiles))
	jobs := make(chan int, len(asmFiles))
	var completed atomic.Int64
	total := int64(len(asmFiles))

	var wg sync.WaitGroup
	for range numWorkers {
		wg.Go(func() {
			for idx := range jobs {
				if ctx.Err() != nil {
					errs[idx] = errBuildCancelled
					continue
				}
				src := asmFiles[idx]
				obj := strings.TrimSuffix(src, ".s") + ".o"
				objFiles[idx] = obj

				cmd := exec.CommandContext(ctx, asBin,
					"-march=armv8.5-a+lse+crypto+fp16+rcpc",
					"-o", obj,
					src,
				)
				var stderr bytes.Buffer
				cmd.Stderr = &stderr
				if err := cmd.Run(); err != nil {
					errs[idx] = fmt.Errorf("assemble %s failed: %w\n%s", filepath.Base(src), err, strings.TrimSpace(stderr.String()))
					continue
				}
				done := completed.Add(1)
				if progress != nil {
					progress(done, total)
				}
			}
		})
	}
	for i := range asmFiles {
		jobs <- i
	}
	close(jobs)
	wg.Wait()

	for _, e := range errs {
		if e != nil {
			return "", e
		}
	}

	targetSo := filepath.Join(outDir, "libps4_game.so")
	ldArgs := []string{
		"-shared",
		"-soname", "libps4_game.so",
		"-z", "noexecstack",
		"-z", "relro",
		"-z", "now",
		"--allow-shlib-undefined",
		"-o", targetSo,
	}
	ldArgs = append(ldArgs, objFiles...)
	if runtimeLib != "" {
		ldArgs = append(ldArgs, runtimeLib)
	}

	cmd := exec.CommandContext(ctx, ldBin, ldArgs...)
	var ldErr bytes.Buffer
	cmd.Stderr = &ldErr
	if err := cmd.Run(); err != nil {
		return "", fmt.Errorf("link libps4_game.so failed: %w\n%s", err, strings.TrimSpace(ldErr.String()))
	}

	// Mark read-only so Android 14+ dynamic code loading policies permit dlopen() from app data.
	_ = os.Chmod(targetSo, 0o444)

	if !keepAsm {
		for _, obj := range objFiles {
			_ = os.Remove(obj)
		}
		for _, src := range asmFiles {
			_ = os.Remove(src)
		}
	}

	return targetSo, nil
}
