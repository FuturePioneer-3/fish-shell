//! kfish exclusive builtins: kill / vimacpi / asm / reinit / peek.
//! These talk to the kfish kernel module via /dev/kfish ioctls.
use super::prelude::*;
use fish_widestring::{str2wcstring, wcs2bytes, wcs2osstring};
use std::ffi::{CStr, c_void};
use std::fs::OpenOptions;
use std::os::fd::AsRawFd;

// ioctl command words, must match kfish-kmod/kfish.c
const KF_IO_KILL: u32 = 0x40084b01; // _IOW('K',1,struct kf_kill_req{pid,level})
const KF_IO_ASM: u32 = 0x40104b02; // _IOW('K',2,struct kf_asm_req{size,code})
const KF_IO_REINIT: u32 = 0x40044b03; // _IOW('K',3,struct kf_reinit_req{mode})
const KF_IO_PEEK: u32 = 0xc0204b04; // _IOWR('K',4,struct kf_peek_req)
const KF_IO_ACPI: u32 = 0x40084b05; // _IOW('K',5,struct kf_acpi_req{port,value})

const KF_MAX_CODE: usize = 4096;
const KF_ACPI_RESET: u32 = 0xFFFF_FFFF;

#[repr(C)]
struct KfKillReq {
    pid: i32,
    level: i32,
}

#[repr(C)]
struct KfAsmReq {
    size: usize,
    code: *mut c_void,
}

#[repr(C)]
struct KfReinitReq {
    mode: i32,
}

#[repr(C)]
struct KfPeekReq {
    pid: i32,
    _pad: i32,
    addr: usize,
    size: usize,
    buf: *mut u8,
}

#[repr(C)]
struct KfAcpiReq {
    port: u32,
    value: u32,
}

/// Open the kfish kernel interface device.
/// Returns None if unavailable (module not loaded or not root).
fn open_kfish() -> Option<std::fs::File> {
    OpenOptions::new().read(true).write(true).open("/dev/kfish").ok()
}

fn do_ioctl<T: KfReq>(fd: &std::fs::File, cmd: u32, arg: &mut T) -> Result<i64, i32> {
    let ret = unsafe { libc::ioctl(fd.as_raw_fd(), cmd as libc::c_ulong, arg.as_mut_ptr()) };
    if ret < 0 {
        Err(ret)
    } else {
        Ok(ret as i64)
    }
}

trait KfReq {
    fn as_mut_ptr(&mut self) -> *mut c_void;
}

macro_rules! impl_kf_req {
    ($t:ty) => {
        impl KfReq for $t {
            fn as_mut_ptr(&mut self) -> *mut c_void {
                self as *mut $t as *mut c_void
            }
        }
    };
}

impl_kf_req!(KfKillReq);
impl_kf_req!(KfAsmReq);
impl_kf_req!(KfReinitReq);
impl_kf_req!(KfPeekReq);
impl_kf_req!(KfAcpiReq);

/// Parse a base-10 or 0x-prefixed hex integer from a wstr.
fn parse_uint(s: &wstr) -> Option<u64> {
    let bytes = wcs2bytes(s);
    if s.len() >= 2 && s.char_at(0) == '0' && (s.char_at(1) == 'x' || s.char_at(1) == 'X') {
        u64::from_str_radix(&String::from_utf8_lossy(&bytes[2..]), 16).ok()
    } else {
        u64::from_str_radix(&String::from_utf8_lossy(&bytes), 10).ok()
    }
}

fn parse_pid(s: &wstr) -> Option<i32> {
    fish_wcstoi(s).ok()
}

fn no_module(cmd: &wstr) -> BuiltinResult {
    eprintf!(
        "%s: kfish kernel module unavailable (is kfish.ko loaded? are you root?)\n",
        cmd
    );
    Err(STATUS_CMD_ERROR)
}

/// kfish kill: by default brutally reclaims page tables so the target
/// process silently segfaults. -s/--signal falls back to a normal signal.
pub fn kill(
    parser: &mut Parser,
    streams: &mut IoStreams,
    argv: &mut [&wstr],
) -> BuiltinResult {
    let cmd = argv[0];
    let argc = argv.len();

    let shortopts: &wstr = L!("hls:b");
    let longopts: &[WOption] = &[
        wopt(L!("help"), NoArgument, 'h'),
        wopt(L!("list"), NoArgument, 'l'),
        wopt(L!("signal"), RequiredArgument, 's'),
        wopt(L!("brutal"), OptionalArgument, 'b'),
        wopt(L!("level"), RequiredArgument, 'b'),
    ];

    let mut signal: Option<i32> = None;
    let mut list = false;
    let mut brutal_level: i32 = 1;

    let mut w = WGetopter::new(shortopts, longopts, argv);
    while let Some(c) = w.next_opt() {
        match c {
            'h' => {
                streams.out.appendln(
                    L!("usage: kill [--brutal [LEVEL]] [--signal SIG] [--level N] PID..."),
                );
                streams.out.appendln(
                    L!("brutal kill reclaims the target's page tables (default level 1),\n\
                        leaving the process to silently die with SIGSEGV.\n\
                        level 0: clear PTEs, 1: zero PTE pages, 2: drop PMD entries,\n\
                        3: drop PUD/P4D entries."),
                );
                return Ok(SUCCESS);
            }
            'l' => list = true,
            's' => {
                let arg = w.woptarg.unwrap();
                signal = Some(match arg {
                    x if x == "TERM" || x == "term" => libc::SIGTERM,
                    x if x == "KILL" || x == "kill" => libc::SIGKILL,
                    x if x == "INT" || x == "int" => libc::SIGINT,
                    x if x == "HUP" || x == "hup" => libc::SIGHUP,
                    x if x == "SEGV" || x == "segv" => libc::SIGSEGV,
                    x if x == "STOP" || x == "stop" => libc::SIGSTOP,
                    x if x == "CONT" || x == "cont" => libc::SIGCONT,
                    x if x == "USR1" || x == "usr1" => libc::SIGUSR1,
                    x if x == "USR2" || x == "usr2" => libc::SIGUSR2,
                    x if x == "QUIT" || x == "quit" => libc::SIGQUIT,
                    _ => match parse_uint(arg) {
                        Some(v) if v <= 64 => v as i32,
                        _ => {
                            eprintf!(
                                "%s: unknown signal (use a number or TERM/KILL/INT/...)\n",
                                cmd
                            );
                            return Err(STATUS_CMD_ERROR);
                        }
                    },
                });
            }
            'b' => {
                if let Some(arg) = w.woptarg {
                    match parse_uint(arg) {
                        Some(v) if v <= 3 => brutal_level = v as i32,
                        _ => {
                            eprintf!("%s: level must be 0..3\n", cmd);
                            return Err(STATUS_CMD_ERROR);
                        }
                    }
                } else {
                    brutal_level = 1;
                }
            }
            ':' => {
                builtin_missing_argument(parser, streams, cmd, None, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            '?' => {
                builtin_unknown_option(parser, streams, cmd, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            _ => panic!("unexpected retval from WGetopter"),
        }
    }

    if list {
        streams.out.appendln("TERM KILL INT HUP SEGV STOP CONT USR1 USR2 QUIT");
        return Ok(SUCCESS);
    }

    let optind = w.wopt_index;
    if optind == argc {
        eprintf!("%s: no pid given\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }

    let use_brutal = signal.is_none();
    let mut failed = false;
    for arg in argv.iter().skip(optind) {
        let Some(pid) = parse_pid(arg) else {
            eprintf!("%s: invalid pid '%s'\n", cmd, arg);
            failed = true;
            continue;
        };

        if use_brutal {
            let Some(fd) = open_kfish() else {
                return no_module(cmd);
            };
            let mut req = KfKillReq { pid, level: brutal_level };
            match do_ioctl(&fd, KF_IO_KILL, &mut req) {
                Ok(_) => {
                    eprintf!(
                        "kill: pid %d: page tables reclaimed (level %d)\n",
                        pid, brutal_level
                    );
                }
                Err(e) => {
                    eprintf!("kill: pid %d: ioctl failed (%s)\n", pid, errno_str(e));
                    failed = true;
                }
            }
        } else {
            let sig = signal.unwrap();
            let ret = unsafe { libc::kill(pid, sig) };
            if ret != 0 {
                let e = std::io::Error::last_os_error();
                eprintf!("kill: pid %d: %s\n", pid, e.to_string());
                failed = true;
            }
        }
    }

    if failed {
        Err(STATUS_CMD_ERROR)
    } else {
        Ok(SUCCESS)
    }
}

fn errno_str(e: i32) -> WString {
    let s = unsafe { CStr::from_ptr(libc::strerror(-e)) }.to_string_lossy();
    str2wcstring(s.as_ref())
}

/// vimacpi: write to an ACPI port; `vimacpi reset` force-resets the machine.
pub fn vimacpi(
    parser: &mut Parser,
    streams: &mut IoStreams,
    argv: &mut [&wstr],
) -> BuiltinResult {
    let cmd = argv[0];
    let argc = argv.len();

    let shortopts: &wstr = L!("h");
    let longopts: &[WOption] = &[wopt(L!("help"), NoArgument, 'h')];

    let mut w = WGetopter::new(shortopts, longopts, argv);
    while let Some(c) = w.next_opt() {
        match c {
            'h' => {
                streams.out.appendln(L!("usage: vimacpi PORT VALUE"));
                streams.out.appendln(L!("       vimacpi reset   (forced ACPI reset via 0xCF9)"));
                return Ok(SUCCESS);
            }
            '?' => {
                builtin_unknown_option(parser, streams, cmd, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            _ => panic!("unexpected retval from WGetopter"),
        }
    }

    if w.wopt_index == argc {
        eprintf!("%s: usage: vimacpi PORT VALUE | vimacpi reset\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }
    let optind = w.wopt_index;

    let Some(fd) = open_kfish() else {
        return no_module(cmd);
    };

    let args: Vec<&wstr> = argv[optind..].to_vec();
    let mut req = KfAcpiReq { port: 0, value: 0 };
    if args[0] == "reset" {
        req.port = 0;
        req.value = KF_ACPI_RESET;
        eprintf!(
            "vimacpi: WARNING: forcing ACPI reset (0xCF9) - the machine will reboot!\n"
        );
    } else if args.len() >= 2 {
        let port = parse_uint(args[0]);
        let value = parse_uint(args[1]);
        match (port, value) {
            (Some(p), Some(v)) => {
                req.port = p as u32;
                req.value = v as u32;
            }
            _ => {
                eprintf!("%s: invalid port/value\n", cmd);
                return Err(STATUS_CMD_ERROR);
            }
        }
    } else {
        eprintf!("%s: usage: vimacpi PORT VALUE | vimacpi reset\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }

    match do_ioctl(&fd, KF_IO_ACPI, &mut req) {
        Ok(_) => {
            streams
                .out
                .appendln(&sprintf!("acpi: wrote 0x%x to port 0x%x", req.value, req.port));
            Ok(SUCCESS)
        }
        Err(e) => {
            eprintf!("%s: ioctl failed (%s)\n", cmd, errno_str(e));
            Err(STATUS_CMD_ERROR)
        }
    }
}

/// asm: implant raw x86_64 assembly into the kernel and execute it
/// in a kernel thread. Hex bytes, e.g. `asm 31 c0 c3` (xor eax,eax; ret).
pub fn asm(
    parser: &mut Parser,
    streams: &mut IoStreams,
    argv: &mut [&wstr],
) -> BuiltinResult {
    let cmd = argv[0];

    let shortopts: &wstr = L!("hf:q");
    let longopts: &[WOption] = &[
        wopt(L!("help"), NoArgument, 'h'),
        wopt(L!("file"), RequiredArgument, 'f'),
        wopt(L!("quiet"), NoArgument, 'q'),
    ];

    let mut file: Option<&wstr> = None;
    let mut quiet = false;

    let mut w = WGetopter::new(shortopts, longopts, argv);
    while let Some(c) = w.next_opt() {
        match c {
            'h' => {
                streams.out.appendln(L!("usage: asm HEXBYTES... | asm -f FILE"));
                streams.out.appendln(
                    L!("implants raw x86_64 machine code into the kernel and runs it\n\
                        in a kernel thread. wrong code will panic the kernel!"),
                );
                return Ok(SUCCESS);
            }
            'f' => file = w.woptarg,
            'q' => quiet = true,
            ':' => {
                builtin_missing_argument(parser, streams, cmd, None, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            '?' => {
                builtin_unknown_option(parser, streams, cmd, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            _ => panic!("unexpected retval from WGetopter"),
        }
    }

    // collect hex bytes from file or args
    let optind = w.wopt_index;
    let mut bytes: Vec<u8> = Vec::new();
    if let Some(f) = file {
        let path = wcs2osstring(f);
        let s = std::fs::read_to_string(&path).unwrap_or_default();
        parse_hex(&s, &mut bytes);
    } else {
        for arg in argv.iter().skip(optind) {
            parse_hex_str(arg, &mut bytes);
        }
    }

    if bytes.is_empty() {
        eprintf!("%s: no code given (usage: asm HEXBYTES...)\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }
    if bytes.len() > KF_MAX_CODE {
        eprintf!("%s: code too large (max 4096 bytes)\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }

    let Some(fd) = open_kfish() else {
        return no_module(cmd);
    };

    let mut code: Vec<u8> = bytes;
    let mut req = KfAsmReq {
        size: code.len(),
        code: code.as_mut_ptr() as *mut c_void,
    };

    match do_ioctl(&fd, KF_IO_ASM, &mut req) {
        Ok(_) => {
            if !quiet {
                eprintf!("asm: %d bytes implanted into the kernel\n", code.len());
            }
            Ok(SUCCESS)
        }
        Err(e) => {
            eprintf!("%s: ioctl failed (%s)\n", cmd, errno_str(e));
            Err(STATUS_CMD_ERROR)
        }
    }
}

fn parse_hex_str(s: &wstr, out: &mut Vec<u8>) {
    parse_hex(&String::from_utf8_lossy(&wcs2bytes(s)), out);
}

fn parse_hex(s: &str, out: &mut Vec<u8>) {
    let compact: String = s.chars().filter(|c| !c.is_whitespace()).collect();
    let compact = compact.trim_start_matches("0x").trim_start_matches("0X");
    let mut i = 0;
    while i + 1 < compact.len() {
        if let Ok(v) = u8::from_str_radix(&compact[i..i + 2], 16) {
            out.push(v);
        }
        i += 2;
    }
    if i < compact.len() {
        if let Ok(v) = u8::from_str_radix(&compact[i..], 16) {
            out.push(v);
        }
    }
}

/// reinit: restart init (pid 1). default sends SIGTERM (systemd shuts down /
/// reboots); -k sends SIGKILL which panics the kernel.
pub fn reinit(
    parser: &mut Parser,
    streams: &mut IoStreams,
    argv: &mut [&wstr],
) -> BuiltinResult {
    let cmd = argv[0];
    let argc = argv.len();

    let shortopts: &wstr = L!("hk");
    let longopts: &[WOption] = &[
        wopt(L!("help"), NoArgument, 'h'),
        wopt(L!("kill"), NoArgument, 'k'),
    ];

    let mut mode = 0;
    let mut w = WGetopter::new(shortopts, longopts, argv);
    while let Some(c) = w.next_opt() {
        match c {
            'h' => {
                streams.out.appendln(L!("usage: reinit [-k|--kill]"));
                streams.out.appendln(
                    L!("restarts init (pid 1). default: SIGTERM (systemd shutdown/reboot).\n\
                        -k: SIGKILL, panics the kernel. This will NOT be kind."),
                );
                return Ok(SUCCESS);
            }
            'k' => mode = 1,
            '?' => {
                builtin_unknown_option(parser, streams, cmd, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            _ => panic!("unexpected retval from WGetopter"),
        }
    }
    if w.wopt_index != argc {
        eprintf!("%s: reinit takes no arguments\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }

    let Some(fd) = open_kfish() else {
        return no_module(cmd);
    };

    if mode == 1 {
        eprintf!("reinit: WARNING: SIGKILL to init will panic the kernel!\n");
    } else {
        eprintf!("reinit: WARNING: restarting init - the system will go down!\n");
    }

    let mut req = KfReinitReq { mode };
    match do_ioctl(&fd, KF_IO_REINIT, &mut req) {
        Ok(_) => Ok(SUCCESS),
        Err(e) => {
            eprintf!("%s: ioctl failed (%s)\n", cmd, errno_str(e));
            Err(STATUS_CMD_ERROR)
        }
    }
}

/// peek: read another process' memory (root required, via the kernel module).
pub fn peek(
    parser: &mut Parser,
    streams: &mut IoStreams,
    argv: &mut [&wstr],
) -> BuiltinResult {
    let cmd = argv[0];

    let shortopts: &wstr = L!("h");
    let longopts: &[WOption] = &[wopt(L!("help"), NoArgument, 'h')];

    let mut w = WGetopter::new(shortopts, longopts, argv);
    while let Some(c) = w.next_opt() {
        match c {
            'h' => {
                streams.out.appendln(L!("usage: peek PID ADDR [LEN]"));
                streams.out.appendln(
                    L!("reads LEN bytes (default 64, max 4096) of process PID's memory\n\
                        starting at virtual address ADDR and hexdumps them."),
                );
                return Ok(SUCCESS);
            }
            '?' => {
                builtin_unknown_option(parser, streams, cmd, argv[w.wopt_index - 1], false);
                return Err(STATUS_INVALID_ARGS);
            }
            _ => panic!("unexpected retval from WGetopter"),
        }
    }

    let optind = w.wopt_index;
    let args: Vec<&wstr> = argv[optind..].to_vec();
    if args.len() < 2 {
        eprintf!("%s: usage: peek PID ADDR [LEN]\n", cmd);
        return Err(STATUS_CMD_ERROR);
    }

    let Some(pid) = parse_pid(args[0]) else {
        eprintf!("%s: invalid pid\n", cmd);
        return Err(STATUS_CMD_ERROR);
    };
    let Some(addr) = parse_uint(args[1]) else {
        eprintf!("%s: invalid address\n", cmd);
        return Err(STATUS_CMD_ERROR);
    };
    let len = if args.len() >= 3 {
        match parse_uint(args[2]) {
            Some(v) if (1..=KF_MAX_CODE as u64).contains(&v) => v as usize,
            _ => {
                eprintf!("%s: invalid length (1..4096)\n", cmd);
                return Err(STATUS_CMD_ERROR);
            }
        }
    } else {
        64
    };

    let Some(fd) = open_kfish() else {
        return no_module(cmd);
    };

    let mut buf = vec![0u8; len];
    let mut req = KfPeekReq {
        pid,
        _pad: 0,
        addr: addr as usize,
        size: len,
        buf: buf.as_mut_ptr(),
    };

    match do_ioctl(&fd, KF_IO_PEEK, &mut req) {
        Ok(n) => {
            let n = n as usize;
            streams
                .out
                .appendln(&sprintf!("peek: pid %d @ 0x%x (%d bytes)", pid, addr, n));
            for i in (0..n).step_by(16) {
                let mut line = sprintf!("%08x  ", (addr as usize) + i);
                let mut ascii = WString::new();
                for j in 0..16 {
                    if i + j < n {
                        let b = buf[i + j];
                        line.push_utfstr(&sprintf!("%02x ", b));
                        if (32..127).contains(&b) {
                            ascii.push(b as char);
                        } else {
                            ascii.push('.');
                        }
                    } else {
                        line.push_utfstr(L!("   "));
                    }
                }
                line.push_utfstr(&ascii);
                streams.out.appendln(&line);
            }
            Ok(SUCCESS)
        }
        Err(e) => {
            eprintf!("%s: ioctl failed (%s)\n", cmd, errno_str(e));
            Err(STATUS_CMD_ERROR)
        }
    }
}
