#!/bin/sh
# Pin the clocks the renderer depends on.
#
# The base image ships ondemand / simple_ondemand. On a 4K HDR pipeline the
# ramp latency is visible as a missed frame long before the average load would
# justify a high clock, and the reference board was run at performance for the
# same reason. CPU policies 0/4/6, the GPU, the DDR controller and the VOP all
# get it; NPU and the video encoders are left on their own governors because
# nothing in this product uses them.
set -u

for p in /sys/devices/system/cpu/cpufreq/policy*; do
    [ -w "$p/scaling_governor" ] || continue
    echo performance > "$p/scaling_governor" 2>/dev/null || true
done

for d in /sys/class/devfreq/*; do
    case "$(basename "$d")" in
        *gpu*|dmc|*vop*)
            echo performance > "$d/governor" 2>/dev/null || true
            ;;
    esac
done

# Report what actually took, for the journal and for the Device page's numbers.
echo "clocks:"
for p in /sys/devices/system/cpu/cpufreq/policy*; do
    echo "  $(basename "$p") $(cat "$p/scaling_governor" 2>/dev/null) $(cat "$p/scaling_cur_freq" 2>/dev/null) kHz"
done
for d in /sys/class/devfreq/*; do
    case "$(basename "$d")" in
        *gpu*|dmc|*vop*)
            echo "  $(basename "$d") $(cat "$d/governor" 2>/dev/null) $(cat "$d/cur_freq" 2>/dev/null) Hz"
            ;;
    esac
done