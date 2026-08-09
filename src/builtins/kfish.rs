//! kfish builtin - 内核级shell命令
//!
//! 与kfish内核模块配合，提供:
//!   kfish load         加载内核模块
//!   kfish status       查看模块状态
//!   kfish kill <pid>   暴力kill（回收四级页表）
//!   kfish lookup <pid> <va> 页表查找
//!   kfish walk <pid> <depth> <va> 页表遍历
//!   kfish take         夺取pid 0
//!   kfish asm <pid> <hex>     汇编注入

use super::prelude::*;
use std::os::unix::io::AsRawFd;

/// kfish ioctl 命令编号（与内核模块 kfish.h 对应）
/// 这些值是 _IOWR/_IOR 宏的完整编码结果（含dir/size位）
const KFISH_CMD_GET_VERSION: u64 = 0x40204b01; // _IOR('K',1,char[32])
const KFISH_CMD_KILL: u64 = 0xc0184b02; // _IOWR('K',2,struct kfish_kill_req)
const KFISH_CMD_LOOKUP: u64 = 0xc0204b04; // _IOWR('K',4,struct kfish_pt_req)
const KFISH_CMD_WALK: u64 = 0xd0184b05; // _IOWR('K',5,struct kfish_pt_walk_req)
const KFISH_CMD_TAKE: u64 = 0xc0204b06; // _IOWR('K',6,struct kfish_take_req)
const KFISH_CMD_ASM: u64 = 0xc1604b07; // _IOWR('K',7,struct kfish_asm_req)

const KFISH_DEV: &wstr = L!("/dev/kfish");
const KFISH_DEV_STR: &str = "/dev/kfish";

/// 与内核模块的ioctl请求结构（与kfish.h的struct对应）
#[repr(C)]
#[derive(Clone, Copy)]
struct KfishKillReq {
    pid: u32,
    mode: u32,
    sig: u32,
    reclaim_pt: u32,
    freed_pages: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct KfishPtReq {
    pid: u32,
    va: u64,
    pa: u64,
    flags: u32,
    level: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct KfishPtWalkReq {
    pid: u32,
    depth: u32,
    va: u64,
    entries: [u64; 512],
    nr_entries: u32,
    present: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct KfishTakeReq {
    target_pid: u32,
    hook_syscalls: u32,
    current_pid: u64,
    init_pid: u64,
    acquired: u32,
}

fn open_kfish() -> Result<std::fs::File, WString> {
    std::fs::File::open(KFISH_DEV_STR)
        .map_err(|e| format!("无法打开 {}: {}（模块未加载？先运行 kfish load）", KFISH_DEV_STR, e).into())
}

/// 零初始化一个 ioctl 请求结构
fn zeroed<T>() -> T {
    unsafe { std::mem::zeroed() }
}

fn do_ioctl<T>(fd: &std::fs::File, cmd: u64, arg: &mut T) -> Result<(), WString> {
    let r = unsafe { libc::ioctl(fd.as_raw_fd(), cmd as libc::c_ulong, arg as *mut T) };
    if r < 0 {
        return Err(format!("ioctl 0x{:x} 失败: {}", cmd, std::io::Error::last_os_error()).into());
    }
    Ok(())
}

fn builtin_kfish_load(streams: &mut IoStreams) -> BuiltinResult {
    // 尝试加载内核模块
    let out = std::process::Command::new("insmod")
        .arg("/lib/modules/kfish.ko")
        .output();
    match out {
        Ok(o) if o.status.success() => {
            streams.out.appendln("kfish: 内核模块已加载");
            Ok(SUCCESS)
        }
        Ok(o) => {
            let err = String::from_utf8_lossy(&o.stderr);
            if err.contains("already") || err.contains("File exists") {
                streams.out.appendln("kfish: 模块已加载");
                Ok(SUCCESS)
            } else {
                streams.err.appendln(&format!("kfish: 加载失败: {}", err.trim()));
                Ok(SUCCESS)
            }
        }
        Err(e) => {
            streams.err.appendln(&format!("kfish: 无法执行 insmod: {}", e));
            Ok(SUCCESS)
        }
    }
}

fn builtin_kfish_status(streams: &mut IoStreams) -> BuiltinResult {
    if let Ok(content) = std::fs::read_to_string("/proc/kfish/status") {
        streams.out.appendln(&content);
        Ok(SUCCESS)
    } else {
        streams.err.appendln("kfish: 模块未加载（运行 kfish load）");
        Ok(SUCCESS)
    }
}

fn builtin_kfish_kill(streams: &mut IoStreams, args: &[&wstr], brutal: bool) -> BuiltinResult {
    if args.is_empty() {
        streams.err.appendln("kfish kill: 需要进程ID");
        return Ok(SUCCESS);
    }
    let pid = match fish_wcstol(args[0]) {
        Ok(p) => p as u32,
        Err(_) => {
            streams.err.appendln("kfish kill: 无效的进程ID");
            return Ok(SUCCESS);
        }
    };

    let fd = match open_kfish() {
        Ok(f) => f,
        Err(e) => {
            streams.err.appendln(&e);
            return Ok(SUCCESS);
        }
    };

    let mut req = KfishKillReq {
        pid,
        mode: if brutal { 1 } else { 0 }, // KFISH_KILL_BRUTAL=1
        sig: 9,                            // SIGKILL
        reclaim_pt: if brutal { 1 } else { 0 },
        freed_pages: 0,
    };

    match do_ioctl(&fd, KFISH_CMD_KILL, &mut req) {
        Ok(()) => {
            if brutal {
                streams.out.appendln(&format!(
                    "kfish: 进程 {} 已暴力回收 {} 页，四级页表已清空",
                    pid, req.freed_pages
                ));
            } else {
                streams.out.appendln(&format!("kfish: SIGKILL 已发送到进程 {}", pid));
            }
            Ok(SUCCESS)
        }
        Err(e) => {
            streams.err.appendln(&e);
            Ok(SUCCESS)
        }
    }
}

fn builtin_kfish_lookup(streams: &mut IoStreams, args: &[&wstr]) -> BuiltinResult {
    if args.len() < 2 {
        streams.err.appendln("kfish lookup: 需要 <pid> <虚拟地址>");
        return Ok(SUCCESS);
    }
    let pid = match fish_wcstol(args[0]) {
        Ok(p) => p as u32,
        Err(_) => return Ok(SUCCESS),
    };
    let va = match fish_wcstoul(args[1]) {
        Ok(v) => v,
        Err(_) => return Ok(SUCCESS),
    };

    let fd = match open_kfish() {
        Ok(f) => f,
        Err(e) => {
            streams.err.appendln(&e);
            return Ok(SUCCESS);
        }
    };

    let mut req = KfishPtReq {
        pid,
        va,
        ..zeroed()
    };

    match do_ioctl(&fd, KFISH_CMD_LOOKUP, &mut req) {
        Ok(()) => {
            streams.out.appendln(&format!(
                "pid={} va=0x{:x} -> 物理地址 0x{:x} (L{}) flags=0x{:x}",
                pid, va, req.pa, req.level, req.flags
            ));
            Ok(SUCCESS)
        }
        Err(e) => {
            streams.err.appendln(&e);
            Ok(SUCCESS)
        }
    }
}

fn builtin_kfish_walk(streams: &mut IoStreams, args: &[&wstr]) -> BuiltinResult {
    if args.len() < 3 {
        streams.err.appendln("kfish walk: 需要 <pid> <层级> <虚拟地址>");
        return Ok(SUCCESS);
    }
    let pid = match fish_wcstol(args[0]) {
        Ok(p) => p as u32,
        Err(_) => return Ok(SUCCESS),
    };
    let depth = match fish_wcstol(args[1]) {
        Ok(d) => d as u32,
        Err(_) => return Ok(SUCCESS),
    };
    let va = match fish_wcstoul(args[2]) {
        Ok(v) => v,
        Err(_) => return Ok(SUCCESS),
    };

    let fd = match open_kfish() {
        Ok(f) => f,
        Err(e) => {
            streams.err.appendln(&e);
            return Ok(SUCCESS);
        }
    };

    let mut req = KfishPtWalkReq {
        pid,
        depth,
        va,
        ..zeroed()
    };

    match do_ioctl(&fd, KFISH_CMD_WALK, &mut req) {
        Ok(()) => {
            streams.out.appendln(&format!(
                "层级L{}: {}/{} 个entry存在",
                depth, req.present, req.nr_entries
            ));
            for (i, e) in req.entries.iter().enumerate().take(16) {
                if *e != 0 {
                    streams
                        .out
                        .appendln(&format!("  [{}] 0x{:016x}", i, e));
                }
            }
            Ok(SUCCESS)
        }
        Err(e) => {
            streams.err.appendln(&e);
            Ok(SUCCESS)
        }
    }
}

fn builtin_kfish_take(streams: &mut IoStreams) -> BuiltinResult {
    let fd = match open_kfish() {
        Ok(f) => f,
        Err(e) => {
            streams.err.appendln(&e);
            return Ok(SUCCESS);
        }
    };

    let mut req = KfishTakeReq {
        ..zeroed()
    };

    match do_ioctl(&fd, KFISH_CMD_TAKE, &mut req) {
        Ok(()) if req.acquired != 0 => {
            streams.out.appendln(&format!(
                "kfish: 已夺取控制权！当前pid={}，挂载到init({})下，权限root",
                req.current_pid, req.init_pid
            ));
            Ok(SUCCESS)
        }
        Ok(()) => {
            streams.err.appendln("kfish take: 夺取失败");
            Ok(SUCCESS)
        }
        Err(e) => {
            streams.err.appendln(&e);
            Ok(SUCCESS)
        }
    }
}

fn builtin_kfish_asm(streams: &mut IoStreams, args: &[&wstr]) -> BuiltinResult {
    if args.len() < 2 {
        streams.err.appendln("kfish asm: 需要 <pid> <十六进制机器码>");
        return Ok(SUCCESS);
    }
    let pid = match fish_wcstol(args[0]) {
        Ok(p) => p as u32,
        Err(_) => return Ok(SUCCESS),
    };
    let hexcode = args[1].to_string();
    if hexcode.len() % 2 != 0 {
        streams.err.appendln("kfish asm: 十六进制长度必须为偶数");
        return Ok(SUCCESS);
    }

    let fd = match open_kfish() {
        Ok(f) => f,
        Err(e) => {
            streams.err.appendln(&e);
            return Ok(SUCCESS);
        }
    };

    // 准备汇编注入请求（复用内核结构，仅解析hex）
    #[repr(C)]
    struct KfishAsmReq {
        pid: u32,
        asm_addr: u64,
        code_len: u64,
        code: [u8; 256],
        saved_ctx: [u32; 16],
        restored: u32,
    }

    let mut req: KfishAsmReq = zeroed();
    req.pid = pid;
    let bytes = hexcode.as_bytes();
    for (i, chunk) in bytes.chunks(2).enumerate() {
        if i >= 256 {
            streams.err.appendln("kfish asm: 代码过长");
            return Ok(SUCCESS);
        }
        let hi = (chunk[0] as char).to_digit(16).unwrap_or(0) as u8;
        let lo = (chunk[1] as char).to_digit(16).unwrap_or(0) as u8;
        req.code[i] = (hi << 4) | lo;
    }
    req.code_len = (hexcode.len() / 2) as u64;

    match do_ioctl(&fd, KFISH_CMD_ASM, &mut req) {
        Ok(()) => {
            streams.out.appendln(&format!(
                "kfish asm: {} 字节注入 pid={} @ 0x{:x}",
                req.code_len, pid, req.asm_addr
            ));
            Ok(SUCCESS)
        }
        Err(e) => {
            streams.err.appendln(&e);
            Ok(SUCCESS)
        }
    }
}

/// kfish builtin 主入口
pub fn kfish(parser: &mut Parser, streams: &mut IoStreams, args: &mut [&wstr]) -> BuiltinResult {
    let cmd = args[0];
    let rest_args = &args[1..];

    // 手动解析（不依赖WGetopter，避免选项解析冲突）
    if rest_args.is_empty() {
        builtin_print_help(parser, streams, cmd);
        return Ok(SUCCESS);
    }

    let sub = rest_args[0];
    let rest = &rest_args[1..];

    if sub == L!("-h") || sub == L!("--help") {
        builtin_print_help(parser, streams, cmd);
        return Ok(SUCCESS);
    }

    if sub == L!("load") {
        builtin_kfish_load(streams)
    } else if sub == L!("status") {
        builtin_kfish_status(streams)
    } else if sub == L!("kill") {
        // 支持 --brutal 参数
        let (brutal, pids): (bool, Vec<&wstr>) = rest.iter().fold(
            (false, Vec::new()),
            |(b, mut v), a| {
                if *a == L!("--brutal") || *a == L!("-b") {
                    (true, v)
                } else {
                    v.push(*a);
                    (b, v)
                }
            },
        );
        builtin_kfish_kill(streams, &pids, brutal)
    } else if sub == L!("lookup") {
        builtin_kfish_lookup(streams, rest)
    } else if sub == L!("walk") {
        builtin_kfish_walk(streams, rest)
    } else if sub == L!("take") {
        builtin_kfish_take(streams)
    } else if sub == L!("asm") {
        builtin_kfish_asm(streams, rest)
    } else {
        streams.err.appendln(&format!("kfish: 未知子命令 '{}'", sub));
        streams.err.appendln("可用: load status kill lookup walk take asm");
        Ok(SUCCESS)
    }
}
