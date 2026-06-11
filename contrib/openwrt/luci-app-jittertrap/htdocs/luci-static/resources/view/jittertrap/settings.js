'use strict';
'require view';
'require form';
'require uci';

return view.extend({
	load: function() {
		return uci.load('jittertrap');
	},

	render: function() {
		var m, s, o;

		m = new form.Map('jittertrap', _('JitterTrap'),
			_('Network measurement and impairment tool. ' +
			  'JitterTrap serves its own web interface; configure the daemon here, ' +
			  'then open the UI in a new tab.'));

		s = m.section(form.NamedSection, 'main', 'jittertrap', _('Settings'));

		o = s.option(form.Flag, 'enabled', _('Enabled'),
			_('Start the JitterTrap daemon at boot.'));
		o.default = '1';
		o.rmempty = false;

		o = s.option(form.Value, 'port', _('Web UI port'));
		o.datatype = 'port';
		o.placeholder = '8080';

		o = s.option(form.Value, 'allowed_ifaces', _('Allowed interfaces'),
			_('Colon-separated list of interfaces allowed for capture. ' +
			  'Leave empty to allow all interfaces.'));
		o.placeholder = 'eth0:eth1';

		o = s.option(form.Button, '_open', _('Web UI'));
		o.inputtitle = _('Open JitterTrap');
		o.inputstyle = 'apply';
		o.onclick = function() {
			var port = uci.get('jittertrap', 'main', 'port') || '8080';
			window.open('http://' + window.location.hostname + ':' + port + '/', '_blank');
		};

		return m.render();
	}
});
