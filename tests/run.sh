#!/usr/bin/env bash
# Offline suites. No hardware, SSH, downloads or root privileges.
set -euo pipefail
cd "$(dirname "$0")/.."
unset UF_NIC UF_SERIAL PYTHONOPTIMIZE UF_FIBER_BANK
if [[ $# == 2 && $1 == --perf ]]; then export UF_PERF_BUILD; UF_PERF_BUILD=$(realpath -m "$2"); shift 2; set -- --perf; fi
if (( $# > 1 )) && [[ $# != 2 || $1 != --candidate || ! $2 =~ ^--(bridge|ipoe)$ ]]; then
    echo 'Use --candidate with --bridge or --ipoe, --perf with a folder, or --router alone.' >&2
    exit 2
fi
if [[ ${1:-} == --full && ( ! -f openwrt/UF-WIFI-RAM.uImage || ! -f openwrt/UF-WIFI.dtb ) ]]; then
    echo 'The full suite needs the RAM image and device tree. Build them with bash openwrt/build.sh first.' >&2
    exit 1
fi
if [[ -z ${1:-} || ${1:-} == --full ]]; then
    if command -v node >/dev/null; then
        node tests/image/test_page.js
    else
        echo 'Skipping panel polling test (Node.js unavailable).' >&2
    fi
    for file in tools/test_{console,backlog,wifi_record,optical_series,wiring,olt_profile}.py vm/test_replay.py \
                image/test_{limits,wan,bank,fiber_bank,translation,events,config,budget,radio,six,guard,upnp}.py perf/test_inputs.py; do
        python3 -B "tests/$file"
    done
    # The full suite breaks every command of the router scripts, not a sample.
    UF_SWEEP=${1:+all} python3 -B tests/image/test_sharing.py
    # The same with the client of the fiber image, which writes a history.
    UF_FIBER_BANK=1 UF_SWEEP=${1:+all} python3 -B tests/image/test_sharing.py
fi
case ${1:-} in
    --mips|--bridge|--candidate|--router|--fiber|--panel)
        : "${UF_QEMU_MIPS:?Set UF_QEMU_MIPS to the qemu-mips-static executable}"
        # ubusd expects uid 0 and creates /var/run/ubus before accepting a
        # socket option. Run the entire guest suite in a private user and
        # network namespace. Only /tmp and /var inside the sandbox are writable.
        [[ $EUID -ne 0 ]] || { echo 'Run the MIPS tests as an ordinary user.' >&2; exit 1; }
        options=()
        command='python3 -B tests/image/test_wifi.py && python3 -B tests/driver/test_mips.py && python3 -B tests/image/test_vlans.py --mips && python3 -B tests/image/test_luci.py'
        if [[ $1 == --candidate ]]; then
            next="$PWD/work/uf-wifi-build/next"
            options=(--ro-bind "$next" /src/work/uf-wifi-build/next --setenv UF_CANDIDATE 1)
            command='python3 -B tests/image/test_luci.py && python3 -B tests/image/test_wifi.py'
        fi
        if [[ $1 == --router ]]; then
            router="$PWD/work/uf-wifi-build/router"
            options=(--ro-bind "$router" /src/work/uf-wifi-build/router --setenv UF_CANDIDATE 1 --setenv UF_ROUTER 1)
        fi
        if [[ $1 == --fiber ]]; then
            fiber="$PWD/work/uf-wifi-build/fiber"
            options=(--ro-bind "$fiber" /src/work/uf-wifi-build/fiber --setenv UF_CANDIDATE 1 --setenv UF_FIBER 1)
            command='python3 -B tests/image/test_fiber.py'
        fi
        if [[ $1 == --panel ]]; then
            # The programs that openwrt/stack/build.sh made, and LuCI's own texts. No image and no private file.
            options=(--ro-bind-try "$PWD/work/openwrt/out" /src/work/openwrt/out
                     --ro-bind-try "$PWD/work/openwrt/feeds/luci/modules/luci-base/po" /src/work/openwrt/feeds/luci/modules/luci-base/po
                     --cap-add CAP_NET_ADMIN --cap-add CAP_NET_BIND_SERVICE --cap-add CAP_SYS_ADMIN)
            command='python3 -B tests/image/test_panel.py && python3 -B tests/image/test_wifi_page.py && python3 -B tests/image/test_connection.py'
        fi
        if [[ $1 == --candidate || $1 == --bridge || $1 == --router ]]; then
            options+=(--cap-add CAP_NET_ADMIN --cap-add CAP_NET_BIND_SERVICE
                      --setenv UF_PARENT_NET "$(readlink /proc/self/ns/net)")
        fi
        if [[ $1 == --bridge || ${2:-} == --bridge ]]; then
            # Only inside the private network, for dnsmasq and the client (67/68).
            options+=(--cap-add CAP_NET_RAW)
            command='python3 -B tests/image/test_bridge.py'
        elif [[ ${2:-} == --ipoe || $1 == --router ]]; then
            # The isolated user needs a second network namespace for the
            # upstream endpoint. Neither namespace has a physical interface.
            options+=(--cap-add CAP_SYS_ADMIN --cap-add CAP_NET_RAW
                      --symlink /tmp/resolv.conf /etc/resolv.conf)
            command='python3 -B tests/image/test_ipoe.py'
            if [[ $1 == --router ]]; then
                command='python3 -B tests/image/test_sharing.py Lives BadMoments Offers Login'
                command+=' && python3 -B tests/image/test_router.py && python3 -B tests/image/test_luci.py'
            fi
        fi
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
        for file in tools/test_{offline,onu_id,native_id}.py image/test_{vlans,ap,wifi,wifi_hours,idle,flows,lists,guests}.py \
                    driver/test_{europa,monitor,startup,guarded,controls,features,memcmp,fiber_pins,fiber_isolation,settle,outage,ready,conntrack,gmac_rx,gmac_hash,gmac_tx,pon_tx,pon_slow,onu_receive,memmove,dsa_receive,fastpath,passing,cache_lines,rings,joined,fuzz}.py; do
            python3 -B "tests/$file"
        done
        ;;
    '')
        export PYTHONPATH="$PWD/tests/driver:$PWD/tests/image:$PWD/tests/tools"
        python3 -B -m unittest test_offline.OfflineTests.{test_rx_only,test_soc_window,test_gmac_route} test_offline.TreeTests test_offline.ServiceTests test_offline.ProtectionTests test_vlans test_idle.{Seconds,Worker}
        python3 -B -m unittest test_wifi.WifiModes test_ap.{Activation,RadioCheck,GeneratedRadioCheck,BoardImage.test_no_transfer_to_unexpected_receiver}
        python3 -B -m unittest \
            test_europa test_onu_id test_native_id test_monitor.TestImage.{test_core,test_wake,test_pins,test_chip,test_held_startup,test_activation,test_channel,test_keys,test_oam,test_storage,test_no_write_methods,test_cli,test_guard_history,test_gtc_history,test_dma_history,test_data_history,test_ingress_history,test_recovery_export,test_dhcp_history,test_guest_status_contention,test_gmac_irq,test_gmac_owner,test_gmac_ring2,test_omcc_gate,test_queue_map,test_gem_status,test_supply_gpio,test_calibration,test_laser_chip,test_laser_switch,test_stop_causes,test_board,test_session_owner,test_provisioning,test_ufwifi_pins,test_burst_timing,test_line_owner,test_packet_buffer,test_lane_guard,test_receiver,test_wan_read_contention,test_lease_timer_history,test_queue_trace,test_cutover_history,test_endpoint_snapshot,test_management,test_tcp_stats,test_ipv4_route,test_virtual_paths} \
            test_monitor.{TestLink,TestReadout} test_startup.TestReplay test_controls.TestControls test_fuzz.TestFuzz.test_provider_input test_fiber_isolation test_settle test_outage test_ready test_joined \
            test_guarded.TestGuarded.{test_native_pon,test_runtime_checks,test_wrong_europa_module,test_no_sampling_after_failed_guard,test_partial_status_kept_as_partial,test_failed_ethernet_keeps_optical_samples} \
            test_features.TestFeatures.{test_radio,test_incomplete_data,test_client_link,test_wrong_wpad,test_no_existing_clients_touched,test_remove_only_created_interface}
        ;;
    *) echo 'Usage: bash tests/run.sh [--full|--mips|--bridge|--router|--pppoe|--fiber|--panel|--perf [FOLDER]|--candidate [--bridge|--ipoe]]' >&2; exit 2 ;;
esac
