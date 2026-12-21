#!/usr/bin/env bash
# Offline suites. No hardware, SSH, downloads or root privileges.
set -euo pipefail
cd "$(dirname "$0")/../openwrt"
unset UF_NIC UF_SERIAL PYTHONOPTIMIZE
case ${1:-} in
    --mips|--bridge)
        : "${UF_QEMU_MIPS:?Set UF_QEMU_MIPS to the qemu-mips-static executable}"
        # ubusd expects uid 0 and creates /var/run/ubus before accepting a
        # socket option. Run the entire guest suite in a private user and
        # network namespace. Only /tmp and /var inside the sandbox are writable.
        [[ $EUID -ne 0 ]] || { echo 'Run the MIPS tests as an ordinary user.' >&2; exit 1; }
        options=()
        command='python3 -B test_wifi.py && python3 -B gpon/test_mips.py && python3 -B test_luci.py'
        if [[ $1 == --bridge ]]; then
            options=(--cap-add CAP_NET_ADMIN --cap-add CAP_NET_RAW --setenv UF_PARENT_NET "$(readlink /proc/self/ns/net)")
            command='python3 -B test_bridge.py'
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
        for file in test_offline.py test_vlans.py test_ap.py test_wifi.py gpon/test_{monitor,startup,guarded,controls,features,onu_id,native_id}.py; do
            python3 -B "$file"
        done
        ;;
    '')
        python3 -B -m unittest test_offline.OfflineTests.test_rx_only test_vlans
        python3 -B -m unittest test_wifi.WifiModes test_ap.{Activation,RadioCheck,BoardImage.test_no_transfer_to_unexpected_receiver}
        (cd gpon && python3 -B -m unittest \
            test_onu_id test_native_id test_monitor.TestImage.{test_core,test_activation,test_channel,test_storage,test_no_write_methods,test_cli} \
            test_monitor.{TestLink,TestReadout} test_startup.TestReplay test_controls.TestControls \
            test_guarded.TestGuarded.{test_native_pon,test_runtime_checks,test_wrong_europa_module,test_no_sampling_after_failed_guard,test_partial_status_kept_as_partial} \
            test_features.TestFeatures.{test_radio,test_incomplete_data,test_client_link,test_wrong_wpad,test_no_existing_clients_touched,test_remove_only_created_interface})
        ;;
    *) echo 'Usage: bash scripts/test.sh [--full|--mips|--bridge]' >&2; exit 2 ;;
esac
