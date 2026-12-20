#!/usr/bin/env bash
# Offline suites. No hardware, SSH, downloads or root privileges.
set -euo pipefail
cd "$(dirname "$0")/../openwrt"
unset UF_NIC UF_SERIAL PYTHONOPTIMIZE
case ${1:-} in
    --full)
        for file in test_offline.py ap/test_ap.py gpon/test_{monitor,startup,guarded,features}.py hybrid/test_{hybrid,optica}.py; do
            python3 -B "$file"
        done
        ;;
    '')
        python3 -B -m unittest test_offline.OfflineTests.test_rx_only
        (cd ap && python3 -B -m unittest test_ap.{Activation,RadioCheck,APImages.test_no_transfer_to_unexpected_receiver})
        (cd gpon && python3 -B -m unittest \
            test_monitor.TestImage.{test_core,test_no_write_methods,test_cli} \
            test_monitor.{TestLink,TestReadout} test_startup.TestReplay \
            test_guarded.TestGuarded.{test_runtime_checks,test_wrong_europa_module,test_no_sampling_after_failed_guard,test_partial_status_kept_as_partial} \
            test_features.TestFeatures.{test_radio,test_incomplete_data,test_link_never_replaced,test_read_only_by_default,test_require_tmpfs,test_exact_link,test_no_existing_clients_touched,test_remove_only_created_interface})
        (cd hybrid && python3 -B -m unittest \
            test_hybrid.Hybrid.{test_read_status,test_tty} test_optica.Optical \
            test_optica.Wired.{test_missing_ethernet,test_route,test_no_link_no_ssh,test_conflicts,test_delete_only_new_address_on_error,test_offline_simulation_never_opens_network,test_no_new_address_if_already_configured})
        ;;
    *) echo 'Usage: bash scripts/test.sh [--full]' >&2; exit 2 ;;
esac
