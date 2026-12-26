// SPDX-License-Identifier: GPL-2.0-only
'use strict';
// A search field on top of the menu. It also knows words that the titles do
// not have, in English and in the language of the page. The menu itself comes from a standard script, a moment later.
(function() {
	const words = {
		'status/overview': 'overview home summary memory uptime version clients',
		'status/connection': 'connection internet history offline drops interruptions speed traffic test signal light diagnostics report log',
		'status/usage': 'usage traffic data month limit counter device graph download upload quality latency loss',
		'status/routes': 'routing route gateway arp neighbours',
		'status/nftables': 'firewall rules nat security',
		'status/logs': 'system log messages errors kernel',
		'status/processes': 'processes memory cpu programs',
		'status/channel_analysis': 'channel analysis wi-fi wifi neighbours signal',
		'status/realtime': 'realtime graphs speed traffic load bandwidth graph usage',
		'network/wan': 'internet provider pppoe dhcp login user password vlan connect laser ip address cgnat',
		'network/gpon': 'gpon fiber onu ont olt serial slid mac optical power signal vlan voice tv',
		'network/devices': 'devices computer phone printer camera name fixed ip address block pause hours children parental dns name servers online',
		'network/forwards': 'forwarding dmz nat open port game server camera remote',
		'network/security': 'security protection firewall virus malware infected attack allow approve permission new device spoofing dns',
		'network/wifi': 'wi-fi wifi wireless name ssid password key guest guests qr code print hours channel scan',
		'network/networks': 'networks socket port lan smart home iot lamp guest guests code codes voucher iptv tv television backup spare second internet failover',
		'network/names': 'names ads advertising tracker blocking block domain dns encrypted private tls printer lan adblock',
		'network/vpn': 'vpn wireguard tunnel remote outside phone dynamic dns ddns duckdns name',
		'network/speed': 'speed test speedtest measure queue qos sqm bufferbloat latency games video calls',
		'network/wireless': 'wireless advanced wi-fi wifi name ssid password key channel signal speed',
		'network/network': 'interfaces lan bridge ethernet cable ip address',
		'network/diagnostics': 'diagnostics ping traceroute dns lookup test',
		'system/system': 'time clock timezone hostname name language log',
		'system/admin': 'password login user erase factory reset two step code totp authenticator',
		'system/lights': 'lights leds led front night dark off profile blink',
		'system/backup': 'backup save restore copy file export import undo back',
		'system/startup': 'startup services boot',
		'system/crontab': 'scheduled tasks cron crontab command script schedule',
		'system/packages': 'software packages programs install remove apk opkg ssh plugin app',
		'system/update': 'update upgrade firmware image version new flash signature signed original bank',
		'system/reboot': 'restart reboot power off schedule planned'
	};
	// Without accents, so that nobody has to type them.
	const bare = text => text.toLowerCase().normalize('NFD').replace(/[\u0300-\u036f]/g, '');
	const menu = document.getElementById('topmenu');
	if (!menu) return;

	function start() {
		const item = document.createElement('li'), field = document.createElement('input'), none = document.createElement('p');
		const pages = [...menu.querySelectorAll(':scope ul a, :scope > li > a:not(.menu)')];
		const shown = () => pages.filter(link => !link.parentNode.hidden);
		const say = link => {
			const path = link.pathname.split('/admin/')[1] ?? '', section = link.closest('.dropdown')?.firstElementChild.textContent ?? '';
			const more = words[path] ?? '';
			return bare([ link.textContent, section, more, more && _(more) ].join(' '));
		};
		const descriptions = pages.map(say);
		function filter() {
			const asked = bare(field.value).split(/\s+/);
			pages.forEach((link, i) => { link.parentNode.hidden = !asked.every(word => descriptions[i].includes(word)); });
			menu.querySelectorAll(':scope > .dropdown').forEach(part => { part.hidden = !part.querySelector('ul > li:not([hidden])'); });
			none.textContent = shown().length ? '' : _('No page found.');
		}
		field.type = 'search';
		field.placeholder = _('Search the menu');
		field.setAttribute('aria-label', field.placeholder);
		field.autocomplete = 'off';
		field.addEventListener('input', filter);
		none.setAttribute('role', 'status');
		item.className = 'uf-find';
		item.append(field, none);
		menu.prepend(item);

		menu.addEventListener('keydown', ev => {
			const stops = [ field, ...shown() ], at = stops.indexOf(ev.target);
			if (ev.isComposing || at < 0) return;
			if (ev.key === 'ArrowDown') stops[at + 1]?.focus();
			else if (ev.key === 'ArrowUp') stops[at - 1]?.focus();
			else if (ev.key === 'Enter' && !at && field.value.trim()) stops[1]?.click();
			else if (ev.key === 'Escape') { field.value = ''; filter(); field.focus(); }
			else return;
			ev.preventDefault();
		});
		document.addEventListener('keydown', ev => {
			if (ev.key !== '/' || ev.ctrlKey || ev.altKey || ev.metaKey || ev.target.closest?.('input,textarea,select,[contenteditable]')) return;
			ev.preventDefault();
			// On a narrow screen the menu is closed.
			if (!(field.checkVisibility?.() ?? field.getClientRects().length))
				document.querySelector('.uf-menu')?.click();
			field.focus();
		});
	}
	if (menu.firstElementChild) return start();
	const wait = new MutationObserver(() => { wait.disconnect(); start(); });
	wait.observe(menu, { childList: true });
})();
