// SPDX-License-Identifier: GPL-2.0-only
// The state of the internet connection over /ubus, for the pages that ask for
// it every few seconds. rpcd keeps this loaded, so an answer starts no program.
'use strict';

import { connect } from 'ubus';
import { timer } from 'uloop';
import { readfile } from 'fs';

// Everyone waits while rpcd does, so not for long.
global.ubus = connect(null, 5);

// Which devices were here, before the bridge forgets the silent ones after
// five minutes. A mistake in it must not end the loop that it shares with rpcd.
let looking;
looking = timer(20000, () => {
	looking.set(240000);
	try { require('luci.ufseen').look(); } catch (e) { warn('uf-panel: ' + e + '\n'); }
});

return {
	'uf-panel': {
		summary: {
			args: { lang: 'en' },
			call: (request) => {
				require('luci.ufwords').speak(request.args.lang);
				let summary = require('luci.controller.ufnet').status().summary;
				// IPv6 can finish after IPv4. Watch its phase without reading settings.
				let phase = match(readfile('/tmp/uf-six/state', 64) ?? '', /^six=v1 phase=([a-z]+)\n$/)?.[1];
				if (phase) summary.six = phase;
				return summary;
			}
		},
		traffic: {
			call: () => require('luci.controller.ufconn').traffic()
		}
	}
};
