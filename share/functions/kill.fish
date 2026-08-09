# localization: tier1
# kfish: prefer our kernel-powered kill builtin (brutal page-table reclaim)
# when available; otherwise wrap the external kill command as stock fish does.
if builtin --names | grep -qx kill
    function kill
        set -l args (__fish_expand_pid_args $argv)
        builtin kill $args
    end
else if command -q kill
    # Only define this if something to wrap exists
    # this allows a nice "command not found" error to be triggered.
    function kill
        set -l args (__fish_expand_pid_args $argv)
        and command kill $args
    end
end
