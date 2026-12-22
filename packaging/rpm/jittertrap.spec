# Built in place from a checkout with its submodules, by scripts/build-rpm.sh.
# No debuginfo: building in place leaves rpm no sources to package with it.
%global debug_package %{nil}

# The bundled libdatachannel is private to jt-server: keep it out of the
# package's automatic Provides and Requires.
%global privlibdir %{_libdir}/jittertrap
%global __provides_exclude_from ^%{privlibdir}/.*$
%global __requires_exclude ^libdatachannel\\.so.*$
%global jtmake BUILD_TYPE=release PKGLIBDIR=%{privlibdir} LICENSEDIR=%{_defaultlicensedir}/%{name}

Name:           jittertrap
Version:        0.09.1
Release:        1%{?dist}
Summary:        Real-time network jitter, throughput and impairment analysis
# jittertrap GPL-2.0-only; bundled: libdatachannel and libjuice MPL-2.0,
# libsrtp and usrsctp BSD-3-Clause, plog and nlohmann-json MIT; web UI:
# jQuery, Mustache, Bootstrap, cbuffer MIT, d3 ISC, pako MIT AND Zlib,
# Font Awesome MIT AND OFL-1.1 AND CC-BY-4.0.
License:        GPL-2.0-only AND MPL-2.0 AND BSD-3-Clause AND MIT AND ISC AND Zlib AND OFL-1.1 AND CC-BY-4.0
URL:            https://github.com/acooks/jittertrap

BuildRequires:  cmake
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  git
BuildRequires:  jansson-devel
BuildRequires:  libcap-devel
BuildRequires:  libnl3-devel
BuildRequires:  libpcap-devel
BuildRequires:  libwebsockets-devel
BuildRequires:  make
BuildRequires:  ncurses-devel
BuildRequires:  openssl-devel
BuildRequires:  pkgconf-pkg-config
BuildRequires:  systemd-rpm-macros
BuildRequires:  zlib-devel
%{?sysusers_requires_compat}

Provides:       bundled(libdatachannel) = 0.24.9
Provides:       bundled(libjuice)
Provides:       bundled(libsrtp)
Provides:       bundled(usrsctp)

%description
JitterTrap measures throughput, packet rate, inter-packet gaps and jitter
on a network interface in real time, shows the top talkers, and can impair
traffic (delay, jitter, loss and rate limit) with netem. It is used through
a web browser.

%prep
# Nothing to unpack: built in place.

%build
%set_build_flags
# distclean also drops a bundled libdatachannel built for another system.
%{__make} distclean
%{__make} %{jtmake}

%install
# Installs the private libdatachannel and its licences too.
%{__make} install DESTDIR=%{buildroot} %{jtmake}
install -D -m 0644 -t %{buildroot}%{_unitdir} \
	deploy/jittertrap.service deploy/jittertrap-monitor.service
install -D -m 0644 deploy/jittertrap.sysusers %{buildroot}%{_sysusersdir}/jittertrap.conf
install -D -m 0644 -t %{buildroot}%{_pkgdocdir} README.md
install -m 0644 deploy/README.md %{buildroot}%{_pkgdocdir}/README.deploy.md
# debian/copyright also covers the web UI's libraries and fonts, with the
# full licence texts.
install -m 0644 LICENSE debian/copyright %{buildroot}%{_defaultlicensedir}/%{name}/

%pre
%sysusers_create_compat deploy/jittertrap.sysusers

# Installed disabled (no preset enables them): both bind to every address and
# the full service can impair traffic on any interface.
%post
%systemd_post jittertrap.service jittertrap-monitor.service

%preun
%systemd_preun jittertrap.service jittertrap-monitor.service

%postun
%systemd_postun_with_restart jittertrap.service jittertrap-monitor.service

%files
%license %{_defaultlicensedir}/%{name}/
%doc %{_pkgdocdir}/
%{_bindir}/jt-server
%{_bindir}/jittertrap-cli
%{_mandir}/man1/jittertrap-cli.1*
%{_mandir}/man8/jt-server.8*
%{privlibdir}/
%{_datadir}/jittertrap/
%{_unitdir}/jittertrap*.service
%{_sysusersdir}/jittertrap.conf

%changelog
* Tue Dec 22 2026 Andrew Cooks <acooks@rationali.st> - 0.09.1-1
- Fix RTP video playback, and RTP loss and keyframe counts

* Sat Dec 19 2026 Andrew Cooks <acooks@rationali.st> - 0.09-1
- First RPM release
