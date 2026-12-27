//! Build script: compile every C source under `<repo>/src/**/*.c` into a
//! static archive `libframecore.a` in `OUT_DIR` and link it into the crate.
//!
//! The `cc` crate is not available offline, so this script shells out to
//! the system C compiler (`$CC` or `cc`), `ar`, and `ranlib` directly via
//! `std::process::Command`. No network access and no external crates.
//!
//! Source selection:
//! - On x86_64: every `.c` file is included. `*_avx2.c` files get
//!   `-mavx2`, `*_avx512.c` files get `-mavx512f -mavx512bw`, `*_sse2.c`
//!   files need no flag (SSE2 is baseline on x86_64), and `*_neon.c` /
//!   `fc_thread_win.c` files are included too — both are guarded empty
//!   translation units on this target, so they are harmless.
//! - On aarch64: `*_avx2.c`, `*_avx512.c`, and `*_sse2.c` files are
//!   excluded (their symbols are only referenced behind runtime CPU
//!   dispatch guards); `*_neon.c` files are included.
//! - On any other target: `*_avx2.c`, `*_avx512.c`, `*_sse2.c`, and
//!   `*_neon.c` files are excluded, leaving the scalar fallbacks.

use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    // bindings/rust -> repo root is two levels up.
    let root = manifest_dir
        .parent()
        .and_then(|p| p.parent())
        .expect("manifest dir two levels below repo root")
        .to_path_buf();
    let src_dir = root.join("src");
    let include_dir = root.join("include");
    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());

    println!("cargo:rerun-if-changed={}", src_dir.display());
    println!("cargo:rerun-if-changed={}", include_dir.display());
    println!("cargo:rerun-if-env-changed=CC");

    // `TARGET` is the target triple (e.g. `x86_64-unknown-linux-gnu`); fall
    // back to `CARGO_CFG_TARGET_ARCH` / the host cfg when it is unset.
    let target = env::var("TARGET").unwrap_or_default();
    let target_arch = if !target.is_empty() {
        target.split('-').next().unwrap_or("").to_string()
    } else {
        env::var("CARGO_CFG_TARGET_ARCH").unwrap_or_default()
    };
    let is_x86_64 = target_arch == "x86_64" || (target.is_empty() && cfg!(target_arch = "x86_64"));
    let is_aarch64 = target_arch == "aarch64" || (target.is_empty() && cfg!(target_arch = "aarch64"));
    let is_unix_target = if target.contains("windows") {
        false
    } else if !target.is_empty() {
        true
    } else {
        cfg!(unix)
    };

    // `CC` may carry arguments (e.g. `cc -m64` or `ccache gcc`); split it
    // on whitespace so the first word is the program and the rest are
    // leading arguments. An empty/whitespace-only `CC` falls back to `cc`.
    let cc_env = env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let mut cc_parts = cc_env.split_whitespace();
    let cc = cc_parts.next().unwrap_or("cc").to_string();
    let cc_args: Vec<&str> = cc_parts.collect();

    let mut sources = Vec::new();
    collect_c_files(&src_dir, &mut sources);
    sources.sort();

    let mut objects = Vec::new();
    let mut excluded = Vec::new();
    for source in &sources {
        let file_name = source
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or_default()
            .to_string();

        let mut extra_flags: Vec<&str> = Vec::new();
        if file_name.ends_with("_avx2.c") {
            if !is_x86_64 {
                excluded.push(source.clone());
                continue;
            }
            extra_flags.push("-mavx2");
        } else if file_name.ends_with("_avx512.c") {
            if !is_x86_64 {
                excluded.push(source.clone());
                continue;
            }
            extra_flags.extend(["-mavx512f", "-mavx512bw"]);
        } else if file_name.ends_with("_sse2.c") {
            if !is_x86_64 {
                excluded.push(source.clone());
                continue;
            }
            // SSE2 is part of the x86_64 baseline: no flag needed.
        } else if file_name.ends_with("_neon.c") {
            if !is_x86_64 && !is_aarch64 {
                excluded.push(source.clone());
                continue;
            }
            // Included on x86_64 (empty TU, guarded by __aarch64__) and on
            // aarch64 (NEON is baseline there): no flag needed either way.
        }

        // Flatten the relative path into a unique flat object file name.
        let rel = source
            .strip_prefix(&root)
            .unwrap_or(source.as_path())
            .to_string_lossy()
            .replace(['/', '\\'], "_");
        let obj_name = rel.trim_end_matches(".c").to_string() + ".o";
        let obj = out_dir.join(obj_name);
        objects.push(obj.clone());

        let mut cmd = Command::new(&cc);
        cmd.args(&cc_args)
            .arg("-std=c17")
            .arg("-O2")
            .arg(format!("-I{}", include_dir.display()))
            .args(&extra_flags)
            .arg("-c")
            .arg(source)
            .arg("-o")
            .arg(&obj);
        run(cmd, &format!("compiling {}", source.display()));
    }

    if !excluded.is_empty() {
        eprintln!(
            "framecore build.rs: excluded {} SIMD source(s) not valid for target arch '{target_arch}'",
            excluded.len()
        );
    }
    assert!(!objects.is_empty(), "no C sources found under {}", src_dir.display());

    let archive = out_dir.join("libframecore.a");
    let mut ar = Command::new("ar");
    ar.arg("rcs").arg(&archive).args(&objects);
    run(ar, "archiving libframecore.a");

    let mut ranlib = Command::new("ranlib");
    ranlib.arg(&archive);
    // `ar rcs` already writes an index; ranlib is best-effort portability.
    if !ranlib.status().map(|s| s.success()).unwrap_or(false) {
        eprintln!("framecore build.rs: warning: ranlib failed (archive index from `ar rcs` still applies)");
    }

    println!("cargo:rustc-link-search=native={}", out_dir.display());
    println!("cargo:rustc-link-lib=static=framecore");
    if is_unix_target {
        println!("cargo:rustc-link-lib=pthread");
        println!("cargo:rustc-link-lib=m");
    }
    println!("cargo:rustc-link-arg=-pthread");
}

fn collect_c_files(dir: &Path, out: &mut Vec<PathBuf>) {
    let entries = match std::fs::read_dir(dir) {
        Ok(e) => e,
        Err(_) => return,
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            collect_c_files(&path, out);
        } else if path.extension().map(|e| e == "c").unwrap_or(false) {
            out.push(path);
        }
    }
}

fn run(mut cmd: Command, what: &str) {
    let status = cmd.status().unwrap_or_else(|e| {
        panic!("framecore build.rs: failed to run command while {what} ({cmd:?}): {e}")
    });
    assert!(status.success(), "framecore build.rs: command failed while {what}: {cmd:?} exited with {status}");
}
