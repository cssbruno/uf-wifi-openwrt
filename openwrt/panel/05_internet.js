'use strict';
'require baseclass';
'require rpc';

// The steps in order: provider details, laser, registration and internet.
const icons = [ 'form', 'laser', 'provider', 'globe' ];
const icon = name => E('i', { 'class': 'ic i-' + name, 'aria-hidden': 'true' });

const summary = rpc.declare({ object: 'uf-panel', method: 'summary', params: [ 'lang' ], reject: true });

return baseclass.extend({
	title: _('Internet'),

	load() {
		return summary(document.documentElement.lang.toLowerCase());
	},

	render(now) {
		return E('div', { 'class': 'uf uf-hero' }, [
			E('div', { 'class': 'uf-title' }, [
				E('span', { 'class': 'uf-pill ' + now.level }, now.headline),
				E('a', { 'class': 'btn cbi-button', 'href': L.url('admin/network/wan') }, _('Open Internet'))
			]),
			E('ol', { 'class': 'uf-path' }, now.steps.map((step, i) =>
				E('li', { 'class': step.level }, [ icon(icons[i]), E('strong', step.name), E('span', step.text) ]))),
			now.address ? E('p', { 'class': 'uf-address' }, [ _('Internet address:') + ' ', E('strong', now.address.ip), {
				shared: ' · ' + _('shared by the provider, no connections from outside'),
				private: ' · ' + _('private, no connections from outside')
			}[now.address.kind] ?? '' ]) : ''
		]);
	}
});
