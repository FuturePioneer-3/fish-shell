# localization: tier1
# kfish: 自定义内置帮助，不依赖浏览器/外部 man 页。
function help --description 'Show help for the kfish shell'
    set -l options h/help
    argparse -n help $options -- $argv
    or return

    if set -q _flag_help
        __fish_print_help help
        return
    end

    set -l item $argv[1]

    # 无参数：显示 kfish 总览
    if not set -q item[1]
        printf '%s\n' \
            'kfish - 内核级 shell（基于 fish）' \
            '' \
            '使用方法: help <命令>' \
            '' \
            '★ 内核级命令（需要 root + 已加载模块 kfish.ko）★' \
            '  kill <PID>            暴力回收目标进程页表，进程静默段错误' \
            '  kill -s <SIG> <PID>   普通信号（如 kill -s 9）' \
            '  vimacpi <PORT> <VAL>  写 ACPI 端口（vimacpi reset 强制复位机器）' \
            '  asm <HEX...>          向内核植入并执行裸 x86_64 机器码' \
            '  reinit [-k]           重启 init；-k 直接 SIGKILL 使内核 panic' \
            '  peek <PID> <ADDR>     跨进程读取目标进程内存并 hexdump' \
            '' \
            '★ 常用 fish 命令 ★' \
            '  cd ls cp mv rm mkdir grep sed awk cat less' \
            '  echo printf read set functions bind abbr' \
            '  for while if switch break continue' \
            '' \
            '试试: help kill / help asm / help peek'
        return 0
    end

    # 有参数：按命令显示
    switch $item
        case kill
            printf '%s\n' \
                'kill - 暴力杀死进程（内核级）' \
                '' \
                '用法:' \
                '  kill <PID>                 默认暴力模式：回收目标页表，进程静默段错误死亡' \
                '  kill -b [LEVEL] <PID>      指定暴力层级 0..3（默认1）' \
                '  kill --level N <PID>       同上' \
                '  kill -s <SIG> <PID>        退回普通信号（TERM/KILL/INT/9 等）' \
                '  kill -l                    列出支持信号' \
                '' \
                '暴力层级:' \
                '  0: 清空 PTE         1: 清零 PTE 页' \
                '  2: 丢弃 PMD 项      3: 丢弃 PUD/P4D 项' \
                '' \
                '示例:' \
                '  kill 1234' \
                '  kill -s 9 1234' \
                '  kill %job'

        case vimacpi
            printf '%s\n' \
                'vimacpi - 写 ACPI 端口（内核级）' \
                '' \
                '用法:' \
                '  vimacpi <PORT> <VALUE>   写 8 位值到指定 I/O 端口' \
                '  vimacpi reset            通过 0xCF9 强制 ACPI 复位（机器立即重启）' \
                '' \
                '示例:' \
                '  vimacpi 0x80 0x2     写调试端口' \
                '  vimacpi 0x64 0xFE    键盘控制器复位（部分主板）' \
                '' \
                '警告: reset 不可逆，直接重启机器！'

        case asm
            printf '%s\n' \
                'asm - 向内核植入并执行机器码（内核级）' \
                '' \
                '用法:' \
                '  asm <HEXBYTES...>     十六进制字节，空格或连续书写' \
                '  asm -f <FILE>         从二进制文件读取' \
                '  asm -q <HEX...>       静默模式（不打印确认）' \
                '' \
                '示例:' \
                '  asm c3               # ret，无害，测试通道' \
                '  asm 31 c0 c3         # xor eax,eax; ret' \
                '  asm fa               # cli 关中断（慎用）' \
                '  asm fb               # sti 开中断' \
                '' \
                '警告: 在内核线程中执行，错误字节会 panic 内核！'

        case reinit
            printf '%s\n' \
                'reinit - 干净重启用户态（内核级）' \
                '' \
                '用法:' \
                '  reinit    pid1 重新 exec /sbin/init，用户态服务全部重新拉起' \
                '' \
                '原理: 放行 init 的 SIGKILL 并拦截 "kill init" panic，' \
                '      emergency_sync 刷盘后让 pid1 重跑 systemd。' \
                '      内核态不重启、CPU 不复位。' \
                '' \
                '警告: 用户态所有会话/进程会被切断重建！'

        case peek
            printf '%s\n' \
                'peek - 跨进程读取内存（内核级）' \
                '' \
                '用法:' \
                '  peek <PID> <ADDR> [LEN]' \
                '    PID  目标进程' \
                '    ADDR 虚拟地址（0x 前缀十六进制）' \
                '    LEN  读取长度，默认 64，最大 4096' \
                '' \
                '示例:' \
                '  peek 1234 0x400000' \
                '  peek 1234 0x7ffd0000 256' \
                '' \
                '输出带 ASCII 列的 hexdump。'

        case '*'
            printf (_ 'help: no fish help topic \'%s\', try \'man %s\'\n') $item $item >&2
            return 1
    end
end
