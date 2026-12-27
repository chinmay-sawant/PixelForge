// Scalar reference implementations of three FrameCore ops, for cross-language
// timing comparison only (not production code). Single file, no cargo deps:
//   rustc -O benchmarks/rust/bench.rs -o bench_rs && ./bench_rs [iterations]
//
// Image: 512x512 packed RGB24, pixel = (x*255/511, y*255/511,
// (x+y)*255/1022) with integer division -- same as benchmarks/bench_simd.c.
// Lines: <op> rust <iters> <us_per_op> <checksum> fnv=<per-output FNV-1a64>
// checksum = sum over iterations of the per-output FNV-1a64.
// FNV-1a64: h=14695981039346656037; per byte { h ^= b; h *= 1099511628211 }.
use std::time::Instant;

const W: usize = 512;
const H: usize = 512;
const RADIUS: i32 = 2;

fn fnv(data: &[u8]) -> u64 {
    let mut hash: u64 = 14695981039346656037;
    for &b in data {
        hash ^= u64::from(b);
        hash = hash.wrapping_mul(1099511628211);
    }
    hash
}

fn clamp_byte(v: i32) -> u8 {
    if v < 0 {
        0
    } else if v > 255 {
        255
    } else {
        v as u8
    }
}

// BT.601 luma, (299,587,114)/1000 rounded to nearest (matching the C
// double-precision luma + round in fc_image_to_grayscale to within float
// edge cases at exact .5 boundaries).
fn grayscale(src: &[u8]) -> Vec<u8> {
    let mut out = vec![0u8; W * H];
    for i in 0..W * H {
        let r = i32::from(src[i * 3]);
        let g = i32::from(src[i * 3 + 1]);
        let b = i32::from(src[i * 3 + 2]);
        out[i] = clamp_byte((299 * r + 587 * g + 114 * b + 500) / 1000);
    }
    out
}

fn clamp_idx(v: i32, dim: i32) -> usize {
    if v < 0 {
        0
    } else if v >= dim {
        (dim - 1) as usize
    } else {
        v as usize
    }
}

// Separable box blur, radius 2, clamped (replicated) edges, uint8 rounding
// after each pass: (sum + count/2) / count, count = 2*radius+1.
fn box_blur(src: &[u8]) -> Vec<u8> {
    let count = (2 * RADIUS + 1) as i32;
    let mut tmp = vec![0u8; src.len()];
    let mut dst = vec![0u8; src.len()];
    for y in 0..H as i32 {
        for x in 0..W as i32 {
            for c in 0..3usize {
                let mut sum: i32 = 0;
                for k in -RADIUS..=RADIUS {
                    let xs = clamp_idx(x + k, W as i32);
                    sum += i32::from(src[((y as usize) * W + xs) * 3 + c]);
                }
                tmp[((y as usize) * W + x as usize) * 3 + c] = ((sum + count / 2) / count) as u8;
            }
        }
    }
    for y in 0..H as i32 {
        for x in 0..W as i32 {
            for c in 0..3usize {
                let mut sum: i32 = 0;
                for k in -RADIUS..=RADIUS {
                    let ys = clamp_idx(y + k, H as i32);
                    sum += i32::from(tmp[(ys * W + x as usize) * 3 + c]);
                }
                dst[((y as usize) * W + x as usize) * 3 + c] = ((sum + count / 2) / count) as u8;
            }
        }
    }
    dst
}

// Direct bilinear resize 512x512 -> 128x128, centre mapping
// src = (d+0.5)*scale-0.5 clamped to [0, dim-1], round half up.
fn bilinear_to_128(src: &[u8]) -> Vec<u8> {
    const DW: usize = 128;
    const DH: usize = 128;
    let scale_x = W as f64 / DW as f64;
    let scale_y = H as f64 / DH as f64;
    let mut out = vec![0u8; DW * DH * 3];
    for dy in 0..DH {
        let mut sy = (dy as f64 + 0.5) * scale_y - 0.5;
        if sy < 0.0 {
            sy = 0.0;
        }
        if sy > (H - 1) as f64 {
            sy = (H - 1) as f64;
        }
        let y0 = sy.floor() as usize;
        let y1 = if y0 + 1 > H - 1 { H - 1 } else { y0 + 1 };
        let fy = sy - y0 as f64;
        for dx in 0..DW {
            let mut sx = (dx as f64 + 0.5) * scale_x - 0.5;
            if sx < 0.0 {
                sx = 0.0;
            }
            if sx > (W - 1) as f64 {
                sx = (W - 1) as f64;
            }
            let x0 = sx.floor() as usize;
            let x1 = if x0 + 1 > W - 1 { W - 1 } else { x0 + 1 };
            let fx = sx - x0 as f64;
            for c in 0..3usize {
                let p00 = f64::from(src[(y0 * W + x0) * 3 + c]);
                let p10 = f64::from(src[(y0 * W + x1) * 3 + c]);
                let p01 = f64::from(src[(y1 * W + x0) * 3 + c]);
                let p11 = f64::from(src[(y1 * W + x1) * 3 + c]);
                let v = (p00 * (1.0 - fx) + p10 * fx) * (1.0 - fy)
                    + (p01 * (1.0 - fx) + p11 * fx) * fy;
                out[(dy * DW + dx) * 3 + c] = clamp_byte((v + 0.5).floor() as i32);
            }
        }
    }
    out
}

fn run_op(name: &str, f: fn(&[u8]) -> Vec<u8>, img: &[u8], iters: u32) {
    let _ = fnv(&f(img)); // warmup
    let start = Instant::now();
    let mut acc: u64 = 0;
    let mut per: u64 = 0;
    for _ in 0..iters {
        per = fnv(&f(img));
        acc = acc.wrapping_add(per);
    }
    let us = start.elapsed().as_nanos() as f64 / 1000.0 / f64::from(iters);
    println!("{} rust {} {:.3} {} fnv={}", name, iters, us, acc, per);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let mut iters: u32 = 5;
    if args.len() == 2 {
        match args[1].parse::<u32>() {
            Ok(v) if v > 0 => iters = v,
            _ => {
                eprintln!("usage: bench_rs [iterations]");
                std::process::exit(2);
            }
        }
    } else if args.len() > 2 {
        eprintln!("usage: bench_rs [iterations]");
        std::process::exit(2);
    }

    let mut img = vec![0u8; W * H * 3];
    for y in 0..H {
        for x in 0..W {
            let off = (y * W + x) * 3;
            img[off] = ((x * 255) / (W - 1)) as u8;
            img[off + 1] = ((y * 255) / (H - 1)) as u8;
            img[off + 2] = (((x + y) * 255) / ((W - 1) + (H - 1))) as u8;
        }
    }

    let ops: [(&str, fn(&[u8]) -> Vec<u8>); 3] = [
        ("grayscale", grayscale),
        ("box_blur_r2", box_blur),
        ("resize_bilinear_512to128", bilinear_to_128),
    ];
    for (name, f) in ops {
        run_op(name, f, &img, iters);
    }
}
