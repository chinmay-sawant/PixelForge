// Scalar reference implementations of three FrameCore ops, for cross-language
// timing comparison only (not production code). Stdlib only.
//
// Usage: go run benchmarks/go/main.go [iterations]  (default 5, warmup 1)
//
// Image: 512x512 packed RGB24, pixel = (x*255/511, y*255/511,
// (x+y)*255/1022) with integer division -- same as benchmarks/bench_simd.c.
// Lines: <op> go <iters> <us_per_op> <checksum> fnv=<per-output FNV-1a64>
// checksum = sum over iterations of the per-output FNV-1a64.
// FNV-1a64: h=14695981039346656037; per byte { h ^= b; h *= 1099511628211 }.
package main

import (
	"fmt"
	"math"
	"os"
	"strconv"
	"time"
)

const (
	w      = 512
	h      = 512
	radius = 2
)

func fnv(data []byte) uint64 {
	var hash uint64 = 14695981039346656037
	for _, b := range data {
		hash ^= uint64(b)
		hash *= 1099511628211
	}
	return hash
}

func clampByte(v int) byte {
	if v < 0 {
		return 0
	}
	if v > 255 {
		return 255
	}
	return byte(v)
}

// BT.601 luma, (299,587,114)/1000 rounded to nearest (matching the C
// double-precision luma + round in fc_image_to_grayscale to within float
// edge cases at exact .5 boundaries).
func grayscale(src []byte) []byte {
	out := make([]byte, w*h)
	for i := 0; i < w*h; i++ {
		r := int(src[i*3])
		g := int(src[i*3+1])
		b := int(src[i*3+2])
		out[i] = clampByte((299*r + 587*g + 114*b + 500) / 1000)
	}
	return out
}

func clampIdx(v, dim int) int {
	if v < 0 {
		return 0
	}
	if v >= dim {
		return dim - 1
	}
	return v
}

// Separable box blur, radius 2, clamped (replicated) edges, uint8 rounding
// after each pass: (sum + count/2) / count, count = 2*radius+1.
func boxBlur(src []byte) []byte {
	count := 2*radius + 1
	tmp := make([]byte, len(src))
	dst := make([]byte, len(src))
	// horizontal: src -> tmp
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			for c := 0; c < 3; c++ {
				sum := 0
				for k := -radius; k <= radius; k++ {
					xs := clampIdx(x+k, w)
					sum += int(src[(y*w+xs)*3+c])
				}
				tmp[(y*w+x)*3+c] = byte((sum + count/2) / count)
			}
		}
	}
	// vertical: tmp -> dst
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			for c := 0; c < 3; c++ {
				sum := 0
				for k := -radius; k <= radius; k++ {
					ys := clampIdx(y+k, h)
					sum += int(tmp[(ys*w+x)*3+c])
				}
				dst[(y*w+x)*3+c] = byte((sum + count/2) / count)
			}
		}
	}
	return dst
}

// Direct bilinear resize 512x512 -> 128x128, centre mapping
// src = (d+0.5)*scale-0.5 clamped to [0, dim-1], round half up.
func bilinearTo128(src []byte) []byte {
	const dw, dh = 128, 128
	scaleX := float64(w) / float64(dw)
	scaleY := float64(h) / float64(dh)
	out := make([]byte, dw*dh*3)
	for dy := 0; dy < dh; dy++ {
		sy := (float64(dy)+0.5)*scaleY - 0.5
		if sy < 0 {
			sy = 0
		}
		if sy > float64(h-1) {
			sy = float64(h - 1)
		}
		y0 := int(math.Floor(sy))
		y1 := y0 + 1
		if y1 > h-1 {
			y1 = h - 1
		}
		fy := sy - float64(y0)
		for dx := 0; dx < dw; dx++ {
			sx := (float64(dx)+0.5)*scaleX - 0.5
			if sx < 0 {
				sx = 0
			}
			if sx > float64(w-1) {
				sx = float64(w - 1)
			}
			x0 := int(math.Floor(sx))
			x1 := x0 + 1
			if x1 > w-1 {
				x1 = w - 1
			}
			fx := sx - float64(x0)
			for c := 0; c < 3; c++ {
				p00 := float64(src[(y0*w+x0)*3+c])
				p10 := float64(src[(y0*w+x1)*3+c])
				p01 := float64(src[(y1*w+x0)*3+c])
				p11 := float64(src[(y1*w+x1)*3+c])
				v := (p00*(1-fx)+p10*fx)*(1-fy) + (p01*(1-fx)+p11*fx)*fy
				out[(dy*dw+dx)*3+c] = clampByte(int(math.Floor(v + 0.5)))
			}
		}
	}
	return out
}

type benchOp struct {
	name string
	fn   func([]byte) []byte
}

func runOp(op benchOp, img []byte, iters int) {
	_ = fnv(op.fn(img)) // warmup
	start := time.Now()
	var acc uint64
	var per uint64
	for i := 0; i < iters; i++ {
		per = fnv(op.fn(img))
		acc += per
	}
	elapsed := time.Since(start)
	us := float64(elapsed.Microseconds()) / float64(iters)
	// Use nanosecond precision for sub-ms accuracy in the printout.
	us = float64(elapsed.Nanoseconds()) / 1000.0 / float64(iters)
	fmt.Printf("%s go %d %.3f %d fnv=%d\n", op.name, iters, us, acc, per)
}

func main() {
	iters := 5
	if len(os.Args) == 2 {
		v, err := strconv.Atoi(os.Args[1])
		if err != nil || v <= 0 {
			fmt.Fprintln(os.Stderr, "usage: main [iterations]")
			os.Exit(2)
		}
		iters = v
	} else if len(os.Args) > 2 {
		fmt.Fprintln(os.Stderr, "usage: main [iterations]")
		os.Exit(2)
	}

	img := make([]byte, w*h*3)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			off := (y*w + x) * 3
			img[off] = byte(x * 255 / (w - 1))
			img[off+1] = byte(y * 255 / (h - 1))
			img[off+2] = byte((x + y) * 255 / ((w - 1) + (h - 1)))
		}
	}

	ops := []benchOp{
		{"grayscale", grayscale},
		{"box_blur_r2", boxBlur},
		{"resize_bilinear_512to128", bilinearTo128},
	}
	for _, op := range ops {
		runOp(op, img, iters)
	}
}
