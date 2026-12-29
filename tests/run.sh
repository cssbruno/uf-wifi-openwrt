#!/usr/bin/env bash
# Offline suites. No hardware, SSH, downloads or root privileges.
set -euo pipefail
cd "$(dirname "$0")/.."
unset UF_NIC UF_SERIAL PYTHONOPTIMIZE UF_FIBER_BANK
if [[ $# == 2 && $1 == --perf ]]; then export UF_PERF_BUILD; UF_PERF_BUILD=$(realpath -m "$2"); shift 2; set -- --perf; fi
if (( $# > 1 )); then echo 'Use one option at a time. Only --perf takes a folder.' >&2; exit 2; fi
if [[ ${1:-} == --full && ! -f work/uf-wifi-build/fiber-bank/UF-WIFI-FIBER-BANK1.uImage ]]; then
    echo 'The full suite needs the image. Build it with bash openwrt/build.sh first.' >&2
    exit 1
fi
if [[ -z ${1:-} || ${1:-} == --full ]]; then
    if command -v node >/dev/null; then
        node tests/image/test_page.js
    else
        echo 'Skipping panel polling test (Node.js unavailable).' >&2
    fi
    for file in tools/test_{console,boot,backlog,wifi_record,optical_series,wiring,olt_profile}.py vm/test_replay.py \
                image/test_{limits,wan,bank,fiber_bank,translation,events,config,budget,radio,six,guard,upnp,publish,sign}.py perf/test_inputs.py; do
        python3 -B "tests/$file"
    done
    # The full suite breaks every command of the router scripts, not a sample.
    UF_SWEEP=${1:+all} python3 -B tests/image/test_sharing.py
    # The same with the client of the fiber image, which writes a history.
    UF_FIBER_BANK=1 UF_SWEEP=${1:+all} python3 -B tests/image/test_sharing.py
fi
case ${1:-} in
    --mips|--bridge|--ipoe|--router|--panel)
        : "${UF_QEMU_MIPS:?Set UF_QEMU_MIPS to the qemu-mips-static executable}"
        # ubusd expects uid 0 and creates /var/run/ubus before accepting a
        # socket option. Run the entire guest suite in a private user and
        # network namespace. Only /tmp and /var inside the sandbox are writable.
        [[ $EUID -ne 0 ]] || { echo 'Run the MIPS tests as an ordinary user.' >&2; exit 1; }
        if [[ $1 != --panel ]]; then
            # The programs come from the router image that only these tests use.
            router="$PWD/work/uf-wifi-build/router"
            [[ -f $router/UF-WIFI-ROUTER-TEST.uImage ]] || { echo 'Run bash openwrt/build.sh --router first.' >&2; exit 1; }
            options=(--ro-bind "$router" /src/work/uf-wifi-build/router --setenv UF_PARENT_NET "$(readlink /proc/self/ns/net)"
                     --cap-add CAP_NET_ADMIN --cap-add CAP_NET_BIND_SERVICE)
        fi
        # --bridge needs raw sockets inside the private network, for dnsmasq and
        # the client (67/68). --ipoe and --router need a second network namespace
        # for the upstream endpoint. Neither one has a physical interface.
        case $1 in
            --mips)
                command='python3 -B tests/image/test_wifi.py && python3 -B tests/driver/test_mips.py && python3 -B tests/image/test_vlans.py --mips' ;;
            --bridge)
                options+=(--cap-add CAP_NET_RAW)
                command='python3 -B tests/image/test_bridge.py' ;;
            --ipoe|--router)
                options+=(--cap-add CAP_SYS_ADMIN --cap-add CAP_NET_RAW --symlink /tmp/resolv.conf /etc/resolv.conf)
                command='python3 -B tests/image/test_ipoe.py'
                if [[ $1 == --router ]]; then
                    options+=(--setenv UF_ROUTER 1)
                    command='python3 -B tests/image/test_sharing.py Lives BadMoments Offers Login'
                    command+=' && python3 -B tests/image/test_router.py && python3 -B tests/image/test_luci.py'
                fi ;;
            --panel)
                # The programs that openwrt/stack/build.sh made, and LuCI's own texts. No image and no private file.
                # The DNS timer test uses the host compiler. On Fedora,
                # /usr/bin/ld resolves through this single alternatives entry.
                options=(--ro-bind-try "$PWD/work/openwrt/out" /src/work/openwrt/out
                         --ro-bind-try /etc/alternatives/ld /etc/alternatives/ld
                         --ro-bind-try "$PWD/work/uf-wifi-build/uf-dot" /src/work/uf-wifi-build/uf-dot
                         --ro-bind-try "$PWD/work/openwrt/feeds/luci/modules/luci-base/po" /src/work/openwrt/feeds/luci/modules/luci-base/po
                         --cap-add CAP_NET_ADMIN --cap-add CAP_NET_BIND_SERVICE --cap-add CAP_SYS_ADMIN)
                command='python3 -B tests/image/test_panel.py && python3 -B tests/image/test_wifi_page.py && python3 -B tests/image/test_connection.py && python3 -B tests/image/test_more_pages.py && python3 -B tests/image/test_dot.py' ;;
        esac
        exec bwrap --unshare-all --uid 0 --gid 0 --die-with-parent \
            --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib64 /lib64 \
            --symlink usr/lib /lib --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group \
            --cap-add CAP_SYS_CHROOT --tmpfs /guest --dev /guest/dev --dev /dev --proc /proc --tmpfs /tmp --tmpfs /var --dir /var/run \
            --ro-bind openwrt /src/openwrt --ro-bind tests /src/tests --ro-bind scripts /src/scripts --ro-bind "$UF_QEMU_MIPS" /qemu-mips-static \
            --clearenv --setenv PATH /usr/bin:/bin --setenv UF_QEMU_MIPS /qemu-mips-static \
            "${options[@]}" --chdir /src /bin/sh -ec "$command"
        ;;
    --pppoe)
        # The router image on the virtual board of tests/vm/build-router.sh.
        : "${UF_QEMU_SYSTEM_MIPS:?Set UF_QEMU_SYSTEM_MIPS to the qemu-system-mips executable}"
        python3 -B tests/vm/test_pppoe_vm.py
        python3 -B tests/vm/test_pppoe_faults_vm.py
        ;;
    --perf)
        # Builds a kernel, so it is not part of the other suites.
        exec python3 -B tests/perf/test_forward.py
        ;;
    --full)
        for file in tools/test_{offline,onu_id}.py image/test_{vlans,ap,wifi,wifi_hours,idle,flows,lists,guests}.py \
                    driver/test_{europa,monitor,ber,startup,memcmp,fiber_pins,fiber_isolation,settle,outage,ready,conntrack,gmac_rx,gmac_hash,gmac_tx,pon_tx,pon_slow,onu_receive,memmove,dsa_receive,fastpath,passing,cache_lines,rings,joined,fuzz}.py; do
            python3 -B "tests/$file"
        done
        ;;
    '')
        export PYTHONPATH="$PWD/tests/driver:$PWD/tests/image:$PWD/tests/tools"
        python3 -B -m unittest test_offline.OfflineTests.{test_rx_only,test_soc_window,test_gmac_route} test_offline.ServiceTests test_offline.ProtectionTests test_vlans test_idle.{Seconds,Worker}
        python3 -B -m unittest test_wifi.WifiModes test_ap
        python3 -B -m unittest \
            test_europa test_onu_id test_monitor.TestImage.{test_core,test_wake,test_pins,test_chip,test_held_startup,test_activation,test_channel,test_keys,test_oam,test_storage,test_no_write_methods,test_cli,test_guard_history,test_gtc_history,test_dma_history,test_data_history,test_ingress_history,test_recovery_export,test_dhcp_history,test_guest_status_contention,test_gmac_irq,test_gmac_owner,test_gmac_ring2,test_omcc_ring,test_omcc_duplex,test_omcc_gate,test_queue_map,test_gem_status,test_supply_gpio,test_calibration,test_laser_chip,test_laser_switch,test_stop_causes,test_board,test_session_owner,test_provisioning,test_ufwifi_pins,test_burst_timing,test_line_owner,test_packet_buffer,test_lane_guard,test_receiver,test_wan_read_contention,test_lease_timer_history,test_queue_trace,test_cutover_history,test_endpoint_snapshot,test_management,test_tcp_stats,test_ipv4_route,test_virtual_paths} \
            test_startup test_ber.Ber.test_native test_fuzz.TestFuzz.test_provider_input test_fiber_isolation test_settle test_outage test_ready test_joined test_television
        ;;
    *) echo 'Usage: bash tests/run.sh [--full|--mips|--bridge|--ipoe|--router|--pppoe|--panel|--perf [FOLDER]]' >&2; exit 2 ;;
esac
