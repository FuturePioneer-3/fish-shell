function fish_greeting
    if not set -q fish_greeting
        set -l line1 '欢迎来到 kfish，内核级交互式 shell'
        set -l line2 \n(printf '输入 %shelp%s 获取 kfish 使用说明，输入 %skill%s 体验内核级力量' (set_color green) (set_color --reset) (set_color red) (set_color --reset))
        set -g fish_greeting "$line1$line2"
    end

    if set -q fish_private_mode && set -q fish_greeting[1]
        set -l line (_ "fish is running in private mode, history will not be persisted.")
        set -g fish_greeting $fish_greeting\n$line
    end

    # The greeting used to be skipped when fish_greeting was empty (not just undefined)
    # Keep it that way to not print superfluous newlines on old configuration
    test -n "$fish_greeting"
    and echo $fish_greeting
end
