#!/usr/bin/env bash
# Offline suites. No hardware, SSH, downloads or root privileges.
set -euo pipefail
cd "$(dirname "$0")/../openwrt"
unset UF_NIC UF_SERIAL PYTHONOPTIMIZE
if (( $# > 1 )) && [[ $# != 2 || $1 != --candidate || ! $2 =~ ^--(bridge|ipoe)$ ]]; then
    echo 'Use --candidate with --bridge or --ipoe, or --router alone.' >&2
    exit 2
fi
if [[ -z ${1:-} || ${1:-} == --full ]]; then
    python3 -B ../scripts/test_console.py
    python3 -B test_wifi_record.py
    python3 -B gpon/test_replay.py
    python3 -B gpon/test_optical_series.py
    python3 -B gpon/test_wiring.py
    python3 -B gpon/test_olt_profile.py
fi
case ${1:-} in
    --mips|--bridge|--candidate|--router)
        : "${UF_QEMU_MIPS:?Set UF_QEMU_MIPS to the qemu-mips-static executable}"
        # ubusd expects uid 0 and creates /var/run/ubus before accepting a
        # socket option. Run the entire guest suite in a private user and
        # network namespace. Only /tmp and /var inside the sandbox are writable.
        [[ $EUID -ne 0 ]] || { echo 'Run the MIPS tests as an ordinary user.' >&2; exit 1; }
        options=()
        command='python3 -B test_wifi.py && python3 -B gpon/test_mips.py && python3 -B test_vlans.py --mips && python3 -B test_luci.py'
        if [[ $1 == --candidate ]]; then
            next="$PWD/../work/uf-wifi-build/next"
            options=(--ro-bind "$next" /work/uf-wifi-build/next --setenv UF_CANDIDATE 1)
            command='python3 -B test_luci.py && python3 -B test_wifi.py'
        fi
        if [[ $1 == --router ]]; then
            router="$PWD/../work/uf-wifi-build/router"
            options=(--ro-bind "$router" /work/uf-wifi-build/router --setenv UF_CANDIDATE 1 --setenv UF_ROUTER 1)
        fi
        if [[ $1 == --candidate || $1 == --bridge || $1 == --router ]]; then
            options+=(--cap-add CAP_NET_ADMIN --cap-add CAP_NET_BIND_SERVICE
                      --setenv UF_PARENT_NET "$(readlink /proc/self/ns/net)")
        fi
        if [[ $1 == --bridge || ${2:-} == --bridge ]]; then
            # Only inside the private network, for dnsmasq and the client (67/68).
            options+=(--cap-add CAP_NET_RAW)
            command='python3 -B test_bridge.py'
        elif [[ ${2:-} == --ipoe || $1 == --router ]]; then
            # The isolated user needs a second network namespace for the
            # upstream endpoint. Neither namespace has a physical interface.
            options+=(--cap-add CAP_SYS_ADMIN --cap-add CAP_NET_RAW
                      --symlink /tmp/resolv.conf /etc/resolv.conf)
            command='python3 -B test_ipoe.py'
            if [[ $1 == --router ]]; then
                command='python3 -B test_router.py && python3 -B test_luci.py'
            fi
        fi
        exec bwrap --unshare-all --uid 0 --gid 0 --die-with-parent \
            --ro-bind /usr /usr --symlink usr/bin /bin --symlink usr/lib64 /lib64 \
            --symlink usr/lib /lib --ro-bind /etc/passwd /etc/passwd --ro-bind /etc/group /etc/group \
            --cap-add CAP_SYS_CHROOT --tmpfs /guest --dev /guest/dev --dev /dev --proc /proc --tmpfs /tmp --tmpfs /var --dir /var/run \
            --ro-bind "$PWD" /src --ro-bind "$UF_QEMU_MIPS" /qemu-mips-static \
            --clearenv --setenv PATH /usr/bin:/bin --setenv UF_QEMU_MIPS /qemu-mips-static \
            "${options[@]}" --chdir /src /bin/sh -ec "$command"
        ;;
    --full)
        for file in test_offline.py test_vlans.py test_ap.py test_wifi.py gpon/test_{europa,monitor,startup,guarded,controls,features,onu_id,native_id}.py; do
            python3 -B "$file"
        done
        ;;
    '')
        python3 -B -m unittest test_offline.OfflineTests.{test_rx_only,test_soc_window,test_gmac_route} test_offline.TreeTests test_offline.ServiceTests test_offline.ProtectionTests test_vlans
        python3 -B -m unittest test_wifi.WifiModes test_ap.{Activation,RadioCheck,BoardImage.test_no_transfer_to_unexpected_receiver}
        (cd gpon && python3 -B -m unittest \
            test_europa test_onu_id test_native_id test_monitor.TestImage.{test_core,test_wake,test_pins,test_chip,test_txdis,test_held_startup,test_activation,test_channel,test_storage,test_no_write_methods,test_cli,test_guard_history,test_gtc_history,test_dma_history,test_data_history,test_ingress_history,test_recovery_export,test_dhcp_history,test_guest_status_contention,test_gmac_irq,test_gmac_owner,test_gmac_ring2,test_omcc_gate,test_queue_map,test_gem_status,test_supply_gpio,test_calibration,test_board,test_lane_guard,test_receiver,test_wan_read_contention,test_lease_timer_history,test_queue_trace,test_cutover_history,test_endpoint_snapshot,test_management,test_tcp_stats,test_ipv4_route,test_virtual_paths} \
            test_monitor.{TestLink,TestReadout} test_startup.TestReplay test_controls.TestControls \
            test_guarded.TestGuarded.{test_gpio30_reservation,test_reserved_tree_comparison,test_native_pon,test_runtime_checks,test_wrong_europa_module,test_no_sampling_after_failed_guard,test_partial_status_kept_as_partial,test_failed_ethernet_keeps_optical_samples} \
            test_features.TestFeatures.{test_radio,test_incomplete_data,test_client_link,test_wrong_wpad,test_no_existing_clients_touched,test_remove_only_created_interface})
        ;;
    *) echo 'Usage: bash scripts/test.sh [--full|--mips|--bridge|--router|--candidate [--bridge|--ipoe]]' >&2; exit 2 ;;
esac
