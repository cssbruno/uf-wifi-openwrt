# GPON-19 to 24 · OLT, instrumentation and service

The bench still needs to report manufacturer, model, version, test port, profile, authorization method, OMCI formats, inventory, VLAN or native service and traffic goal. Record only technical characteristics. Do not keep subscriber identifiers, credentials or secrets. For each instrument, record range, unit, uncertainty, calibration reference and ability to capture bursts. The planned setup is an isolated test OLT, an instrumented optical path with documented attenuation and the ONU under test. The responsible technician defines limits, interruption conditions and return before the optical stage.

## GPON-19 · Check the OLT profile, the offer and the measurement

The [checker](../../openwrt/gpon/olt_profile.py) reads local files and checks the project's image. Use the development tree with the local image available. The tool does not communicate with the OLT or the ONU. It does not change switch tables or enable the fiber.

Keep a copy of the [blank record sheet](../../openwrt/gpon/olt-profile.json) outside the repository. Keep the public template free of bench data. The [example record sheet](../../openwrt/examples/olt-profile.json) is fictitious and uses the [virtual scheduler](../../tests/vm/queue-profile.json). Its values cannot be used to program the board.

| Group | How to fill in |
| --- | --- |
| Source and version | Keep `format`. Use `simulation` or `bench` in `source` and the eight-digit lowercase hexadecimal CRC32 of the image under study. |
| `olt` | Record manufacturer, model and version. Use local references for the port and the profile. Omit subscriber data. |
| `registration` | Specify `sn_only`, `sn_with_password` or `other`. Declare separately whether the scope was confirmed, whether the ONU has its own registration and whether there will be OLT readings. Do not include serial numbers, passwords or keys. The record sheet does not prove authorization. |
| `assignments` | Use integers for fixed values and `dynamic` for negotiated assignments. In `alloc_id`, `onu_id` requires the same value as the ONU-ID and the OMCC position. Both `dynamic` and an integer from 256 to 4095 require explicit assignment in another position. |
| `service` | Provide OMCI instances, queues, descriptors, SIDs, expected encryption, untagged traffic and VLANs in ascending order, without repetitions. Use `missing` when GAL, IW or inventory are proven absent. Check separately the format of the last service change and the formats the inventory supports. |
| `access` | Use `dhcpv4`, `static`, `pppoe` or `other`. VLAN 0 represents the untagged service. The comparison with QEMU traffic covers DHCPv4 on VLAN 600. |
| `goals` | Declare the IPv4 MTU in bytes, the minimum TCP rates in kbit/s, the maximum UDP echo loss in parts per million and the RTT 95th percentile limit in microseconds. Define the limits with the person responsible for the service. |

Leave `null` in each unknown piece of information. `false` expresses an explicit negative and `0` may be a valid service value. The checker rejects extra or repeated fields. The OLT's private labels are kept out of the output. The `additional_authentication` indication translates only the declared method. A method other than the two provided for keeps GPON-22 open.

Run the examples from the project root. The first call should list 37 open items and exit with code 1. The second performs the complete comparison of the example with the recorded files.

```sh
python3 -B openwrt/gpon/olt_profile.py --profile openwrt/gpon/olt-profile.json

python3 -B openwrt/gpon/olt_profile.py --profile openwrt/examples/olt-profile.json \
  --omci openwrt/examples/omci-profile.json --scheduler tests/vm/queue-profile.json \
  --olt openwrt/examples/olt.json --onu openwrt/examples/onu.status \
  --queues openwrt/examples/queues.json --wan openwrt/examples/wan.status \
  --traffic openwrt/examples/traffic.json --qemu-series tests/data/recoveries.zip
```

The output reports how far the check progressed.

1. `sheet` lists the open items in `missing_items` and the conflicts in `differences`. Complete filling allows analysis of the other files.
2. `planning` uses `--omci` and `--scheduler` together. The sequence must retain the path after the last reset. The OMCI file's `tcont` starts the inventory. The plan's `service.tcont` selects an instance within it and requires a Set on that instance. For [subscriber inventories](OFFLINE-CHECKS.md#subscriber-and-router-inventory), the checker also requires an upstream queue on that T-CONT, Ethernet interworking for the service CTP and GAL, a bridge and at least two bridge ports. The count excludes the reserved multicast port 47/0xffff. These are structural checks. A Set's mask does not reveal the programmed value or whether there was a change. A partial MIB reading appears with the available total and the number of lines read.
3. `capture` adds `--olt`, `--onu` and `--queues`. Compare the service observed in O5 with the profile and see whether the selected route matches the expected one. When applicable, include `--wan` with the v2 reading of VLAN 600 in the same generation.
4. `virtual_traffic` also requires the WAN and the `--traffic` and `--qemu-series` pair. The checker checks the recoveries ZIP and the session, revision, generation, interface and times of the three rounds of the first reservation. It evaluates the goals only in the corresponding DHCPv4 round. The planning sequence and the OMCI messages that generated the capture are separate evidence.

To reconstruct the data from a single virtual console, keep the file at the original path indicated in the header. New captures include the size and SHA-256 of the console bytes in `host.log`. Keep the original line breaks. The comparison detects an accidental substitution when the header remains intact. Old pairs remain subject to the controls of the source format. In the second call, keep `--profile`, `--omci`, `--scheduler` and `--olt`. Replace the other options with `--qemu-capture path/host.log path/console.log`. The program requires the guest table, validates the virtual machine shutdown and reconstructs the exports in memory. This is the only mode that produces `console_checked=true`. With loose files, compatible generation numbers and times are not enough to demonstrate a common origin.

To check the ten outputs already exported from a capture with `gemwindow=v1`, run the command below at the project root, adjusting the paths for a single round. `test_vm.py` returns 0 on confirmation and 2 when it refuses the comparison. The `--verify-exports` option only compares the indicated files. A missing or mismatched file interrupts the check and stays as it was. Without this option, reproduction requires new paths to generate the outputs.

```sh
python3 -B tests/vm/test_vm.py --replay work/my-run/host.log work/my-run/console.log \
    --verify-exports --traffic traffic.json --queues queues.json --recoveries recoveries.zip \
    --omci omci.csv --gmac gmac.txt --scheduler scheduler.txt --endpoints endpoints.txt \
    --descriptors descriptors.json --signal signal.json --gem gem.json
```

In previous captures, omit the options that did not exist in the version recorded in `host.log`. A capture without `gemwindow=v1` remains eligible for the original checks.

In `olt_profile.py`, code 0 indicates consistency at the requested level, 1 indicates open items or mismatches and 2 indicates invalid arguments or records. The output always keeps `physical_trial=false`. The actual OLT identification, registration and service delivery still depend on the bench.

## GPON-20 · Review the meter documentation

The [blank item](../../openwrt/gpon/instrument.json) has 29 fields to fill in. In a local copy, use the same label for each component in all the round's files. Use short references to local documents for the model, certificate, diagram, interruption criteria and return procedure. The program only checks the filling and the correspondences between files. Reviewing the documents is up to the person responsible for the bench.

From the project root, use the first command to list what is missing before you have readings. It exits with code 1 while there are blank fields. The second checks a fictitious record sheet. The third compares that sheet with the four simulated pairs.

```sh
python3 -B openwrt/gpon/optical_series.py --instrument openwrt/gpon/instrument.json
python3 -B openwrt/gpon/optical_series.py --instrument openwrt/examples/instrument.json
python3 -B openwrt/gpon/optical_series.py openwrt/examples/onu-series.json \
  openwrt/examples/meter-series.json --signal tests/data/signal.json \
  --instrument openwrt/examples/instrument.json
```

- Provide the start and end dates of the declared validity and the measurement date as `YYYY-MM-DD`. The comparison includes both end days. For an advance review, use the planned date and check again with the actual date. The PC clock does not replace the measurement date.
- Use local identifiers of up to 48 characters, starting with a letter or digit. Period, hyphen and underscore are also accepted. `calibration` identifies the ONU reference. `certificate` identifies the instrument reference. Leave unknown data as `null`.
- Record the setup's attenuation in dB and the meter's limitations for each direction. The uncertainty used in the series must cover the documented minimum for power in dB and for time in ns. Power values in dBm and magnitudes in dB are decimal strings. Times are integers.
- The range margin uses the complete power interval, with uncertainty. The smallest guaranteed window deducts the time uncertainty at both ends. The datasheet's minimum duration is the one required by the instrument in that mode. A zero margin coincides with the declared limit. A negative margin keeps the result pending.
- The joint check requires confirmation of isolation and of burst measurement capability in the corresponding records. If there is an open item, the individual results remain available, but the program omits the series maximums and the consolidated margins. Without `--instrument`, the original comparison does not evaluate the datasheet.

The margins describe only compatibility with the specified meter. The [example datasheet](../../openwrt/examples/instrument.json) does not establish the board's limits. Approval of the setup and of the feedback remains open.

## How to check the GEM observation

The [optional reader](../../openwrt/gpon/rtl9607c_gem.h) needs an independent indication from the data engine, with the time of each sample in `CLOCK_BOOTTIME` nanoseconds. It remains to identify the source in the board revision, verify which fields are available and measure the time of two observations with the queue check. The five-second deadline used in QEMU serves only for emulation. A hung operation still requires a limit on the bus itself.

1. Compare the session, revision, generation, ONU-ID, Alloc-ID, GEM and both SIDs with the active reservation. The queues and the VLAN grant must remain valid until the last reading.
2. Check both directions in the closed phase and repeat during service. The values from the RX decoder and the TX GEM confirm the binding. Only the independent source can indicate whether the service is in clear or active mode.
3. Correlate the result with the OLT reading of the same interval. If an indication is missing or there is a mismatch, record the reason and keep acceptance pending. Repeat after reconfiguration and recovery. Record only the observed state and the lab identifiers needed for the comparison.

### Service series in the same boot

To test the check with [fictitious data](../../openwrt/examples/service-series.json), run at the project root.

```sh
python3 -B openwrt/gpon/olt_profile.py \
  --profile openwrt/examples/olt-profile.json \
  --scheduler tests/vm/queue-profile.json \
  --service-series openwrt/examples/service-series.json
```

The three records in the example exercise the initial grant, a reconfiguration and a new registration. Each file covers a single boot. For a future test, use the lab's sanitized plans and the route table of the corresponding revision. The program compares local files. Code 0 indicates consistency among the supplied data, 1 indicates an open item or mismatch and 2 indicates invalid input.

| Field | What to record |
| --- | --- |
| `source`, `crc32` and `limit_ns` | Keep the same source and image in the files. The exclusive sampling deadline comes from the qualified reader. The values in the example are fictitious. |
| `olt` | Record the observed service and the interval in which the OLT confirmed its stability. Convert both ends to the ONU's `CLOCK_BOOTTIME` scale and report the maximum alignment error in `error_ns`. With this error deducted from each end, the interval must cover the entire ONU reading. |
| `onu` | Save the output of `uf-gpon binding` immediately before and after the measurement, with the instants that bound the collection. The generation and service must remain the same. |
| `engine` | Use the independent reading of `uf_rx2_measure_gem` in the `gemwindow=v1` format. The four instants bound the operation and the two confirmations. The line also identifies the session, revision, generation, ONU-ID, Alloc-ID, GEM and SIDs. Report only the observed state in `encrypted`. If the source is unavailable, use `null`. |
| `event` and `withdrawal` | Start with `initial` and a null `withdrawal`. Between two grants, record the instant of `binding=unavailable` after the previous interval and before the next, taking the OLT error into account. The generation must advance. Use `reconfiguration` for a new revision in the same session with the same ONU-ID. Use `new_registration` for a new session, even when the OLT reuses the ONU-ID. |

If the service plan changes, supply `--profile-after` with the second record sheet. It takes effect from the first reconfiguration onward. The checker requires the same bench, port and registration method. Separate boot changes into distinct files. The comparison depends on the provenance of the records and on the reported synchronization. The passive image does not yet have the engine's physical indication.

In the virtual machine, the `--gem` option of [test_vm.py](../../tests/vm/test_vm.py) writes the three measurements of the [integrated scheduler](../../tests/data/gem.json). Each one belongs to the [traffic](../../tests/data/signal-traffic.json) and the [recoveries](../../tests/data/signal-recoveries.zip) of the same run. This series with a simulated OLT serves to verify the order of events in the guest.

To check the three files against each other without the console, use the command below. The output reports the generation, the reading duration in nanoseconds and the state observed for each failure.

```sh
python3 -B openwrt/gpon/gem_history.py tests/data/gem.json \
  --traffic tests/data/signal-traffic.json \
  --qemu-series tests/data/signal-recoveries.zip
```

## Transitions provided for by the implementation

| Transition | Event and clock of the [activation model](../../openwrt/gpon/onu_activation.c) | Future correlation at the test OLT |
| --- | --- | --- |
| O1 → O2 | Synchronization with identity available. Entry with transmission inhibited. The controller's supervision must already be valid. | Record the ONU synchronization and the start of the OLT's discovery window. |
| O2 → O3 | Valid reception of the upstream parameters. Start of TO1. | Compare the discovery event and the response within the interval provided for by the profile. |
| O3 → O4 | ONU-ID assignment for the test ONU. The remaining TO1 time is preserved. | Compare the assignment and the start of the delay adjustment. |
| O4 → O5 | `Ranging_Time` for the active assignment. TO1 is ended. | Check the operational state on both sides. Record authorization, OMCC, OMCI and data service separately. |
| O3/O4 → O2 | TO1 expired. In the model the deadline is 10,000,000 µs. | Previous assignment discarded. A late response cannot reopen service. |
| O5 → O6 | Loss of synchronization in the state machine. TO2 is 100,000 µs and a repeated loss does not renew it. | Correlate alarm and traffic interruption. The controller may end the session as protection before recovery. |
| O6 → O1/O4/O5 | TO2 expiry, broadcast or directed POPUP, respectively. The return to O4 starts a new TO1. | Verify which path was observed. Complete recovery in QEMU uses a new session and new provisioning. |
| Deactivation and O7 | A valid deactivation removes the assignment. The stop state requires an applicable event to exit. | Distinguish administrative shutdown from loss of signal. Measure whether the old queues and authorization were withdrawn. |

The deadlines above are protocol constants in the code. The board's electrical limits for startup, supervision and DMA remain unknown. Check the monotonic origin of time and the instants of entry, event, acknowledgment and shutdown. Discard events from another session. The simulation does not determine the OLT's registration method.

The `--omci-profile` checker compares the structure of the inventory and requests. Use `--omci-sequence` with the [42 common requests](../../openwrt/examples/omci-sequence.json) or the [subscriber and router inventory](OFFLINE-CHECKS.md#subscriber-and-router-inventory) to review the order from the initial MIB. Record one line per new transaction. Keep the real MIB counter and retransmissions separately. For a router, identify the intended service by its T-CONT, GEM CTP, GAL and IW instances. Compare the independent GEM observation with the ONU state in the same generation. An unknown field remains pending.

## Check the inventory and the QEMU repetitions

The OMCI matrix records the virtual session that begins after the last withdrawal of the data service. The first command checks a matrix on its own. The second also compares it with the OMCI excerpt of the console from the same run.

```sh
python3 -B openwrt/gpon/omci_history.py omci.csv
python3 -B openwrt/gpon/omci_history.py omci.csv --console work/my-run/console.log
```

The repository does not keep a matrix. To generate these files, add `--omci omci.csv --capture work/my-run` to the [local test](../develop/VIRTUAL-KERNEL.md#save-and-replay-a-run). Choose new destinations. The [checker](../../openwrt/gpon/omci_history.py) requires a new session independent of the last data grant. The matrix keeps only simulation metadata. The complete header and console stay on the PC.

1. Check the ten basic lines before configuration. Requests 18 to 21 assign the T-CONT and create the GEM CTP, the GAL and the Ethernet interworking.
2. Compare the readings with the eleven extended lines after configuration. The guest internally compares the attributes with the expected fictitious data. The CSV keeps only the number of bytes.
3. In requests 38 to 42, check the three deletions, the MIB reset and the counter reading of zero. The path revision reaches 10 after eight changes.
4. On each line, RX and TX increase twice. The repeated response must be identical and preserve the state and the read clock. The microsecond columns include the VM's processing. Use the round's console to check the exact times.

## Check the inventory descriptors in QEMU

The record of 168 descriptors accompanies virtual session 180. To produce another record, add `--descriptors descriptors.json` to the `test_vm.py` run or to the reprocessing of a console with an `omd=v1` or `omd=v2` block. Version 2 is for guests that send OMCI with the base `0x30800000`. The four samples of the [example](../../openwrt/examples/descriptors.json) are from another session. Use the option below on its own when checking the inventory.

```sh
python3 -B openwrt/offline.py --omci-descriptors descriptors.json --json
```

Each request in the matrix has four consecutive records. The first two show the reception of the request and the transmission of the response. The other two show the repetition. Compare the last position of each ring with the return to position zero. The [decoder](../../openwrt/gpon/descriptor_history.py) checks the frame length and control words against the expected sequence. Queue 4 and the query command come from the driver's transmission plan. The test does not yet determine the port, the control fields or the FCS handling on the physical revision.

The file does not demonstrate acceptance by the OLT or the validity of the board's inventory. For a future bench comparison, keep the source and version separate and discard private attribute values.

## GPON-12, 15, 20 and 21 · Loss of signal and recovery

The [guest observer](../../tests/vm/guest_signal.h) uses the readings already made by the driver. It records the simulated alarm, the acknowledgment of the PON interrupt with the LAN one still pending, the two deltas, the TX inhibition, the cut, the stop and the restart request. It then records O2, O3, O4, O5 and the return of service. The five superframe samples use the read instant in the guest. The restart request does not measure the return of light.

To save another run, add `--signal signal.json --traffic traffic.json --recoveries recoveries.zip` to the `test_vm.py` call or to the reprocessing of a console that contains `opttrace=v1`. Keep the three files from the same run. The [checker](../../openwrt/gpon/signal_history.py) cross-checks the sessions and times against the two associated files and accepts `--console` to also compare the original events. The [recovery ZIP](../../tests/data/recoveries.zip) of the traffic example belongs to another round.

```sh
python3 -B openwrt/gpon/signal_history.py tests/data/signal.json \
  --traffic tests/data/signal-traffic.json --qemu-series tests/data/signal-recoveries.zip
python3 -B openwrt/gpon/optical_series.py openwrt/examples/onu-series.json \
  openwrt/examples/meter-series.json --signal tests/data/signal.json
```

The second command compares [ONU readings](../../openwrt/examples/onu-series.json) with [instrument windows](../../openwrt/examples/meter-series.json). The power levels, return reference, windows and limits are fictitious. The QEMU times only give context to this example. Do not use these values as a board specification.

- Identify a single round with local labels without personal data. Record revision, transceiver, calibration, OLT, instrument, measurement point and return procedure. The identification by itself does not attest to the bench's qualification.
- In both files, use the same CRC, source, order, phase and increasing burst identifier. From 2 to 64 pairs are accepted, with readings before and after. On resumption, session and generation advance by one. For independent data, use a null `signal_sha256` and omit `--signal`. Only a simulation may use the QEMU record.
- All instants are monotonic in ns. Add `offset_ns` to the instrument clock to express it on the ONU scale. The declared uncertainty must also cover the error of this adjustment in the round. The entire reading, including the uncertainty, must fit within the narrowest window guaranteed by the instrument. Windows of the same direction cannot overlap or reach the interruption.
- Record power levels in dBm and uncertainties and tolerances in dB as decimal strings. The absolute deviation plus the instrument uncertainty must fit within the tolerance supplied for each direction. The LOS delay uses the smallest and largest possible intervals. The loss and return limits are independent.
- Use `null` for an unknown measurement. The comparator returns code 0 when the values are consistent, 1 with open items and 2 if the files are invalid or incompatible. Even with code 0, the program does not run a physical test or authorize transmission.
