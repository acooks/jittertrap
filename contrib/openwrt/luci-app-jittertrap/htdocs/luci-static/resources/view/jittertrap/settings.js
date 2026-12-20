'use strict';
'require view';
'require form';
'require uci';

return view.extend({
	render: function() {
		var m, s, o;

		m = new form.Map('jittertrap', _('JitterTrap'),
			_('Network measurement and impairment tool. ' +
			  'JitterTrap serves its own web interface; configure the daemon here, ' +
			  'then open the UI in a new tab.'));

		s = m.section(form.NamedSection, 'main', 'jittertrap', _('Settings'));

		o = s.option(form.Flag, 'enabled', _('Enabled'),
			_('Run the JitterTrap server. It has no authentication: ' +
			  'anyone who can reach its port can watch traffic statistics ' +
			  'and impair interfaces.'));
		o.default = '0';
		o.rmempty = false;

		o = s.option(form.Value, 'port', _('Web UI port'));
		// Not below 1024: jt-server runs without CAP_NET_BIND_SERVICE
		o.datatype = 'range(1024,65535)';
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
